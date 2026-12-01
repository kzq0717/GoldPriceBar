#include "PublishService.h"
#include "AgentService.h"
#include "AgentAiService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHttpMultiPart>
#include <QHttpPart>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLinearGradient>
#include <QMessageAuthenticationCode>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QRegularExpression>
#include <QTextStream>
#include <QTimer>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <map>

namespace {

QString g_wechatBaseUrlOverride;
QString g_xTweetUrlOverride;

QString extractJsonObjectFromText(const QString &raw) {
    QString text = raw.trimmed();
    static QRegularExpression reFence(QStringLiteral("```(?:json)?\\s*([\\s\\S]*?)\\s*```"),
                                      QRegularExpression::CaseInsensitiveOption);
    const auto m = reFence.match(text);
    if (m.hasMatch()) {
        text = m.captured(1).trimmed();
    }
    const int objIdx = text.indexOf(QLatin1Char('{'));
    const int objEnd = text.lastIndexOf(QLatin1Char('}'));
    if (objIdx >= 0 && objEnd > objIdx) {
        return text.mid(objIdx, objEnd - objIdx + 1);
    }
    return text;
}

QString sanitizeFolderSlug(const QString &raw) {
    QString s = raw.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[^a-zA-Z0-9_\\-\\x{4e00}-\\x{9fa5}]+")), QStringLiteral("_"));
    if (s.isEmpty()) s = QStringLiteral("item");
    return s.left(48);
}

QByteArray rfc3986Encode(const QString &input) {
    return QUrl::toPercentEncoding(input, QByteArray("-._~"));
}

void drawWrappedText(QPainter &p, const QRect &rect, const QString &text, const QColor &color, const QFont &font, int flags = Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap) {
    p.save();
    p.setPen(color);
    p.setFont(font);
    p.drawText(rect, flags, text);
    p.restore();
}

} // namespace

PublishService& PublishService::instance() {
    static PublishService inst;
    return inst;
}

PublishService::PublishService(QObject *parent)
    : QObject(parent)
    , m_directNam(new QNetworkAccessManager(this))
    , m_proxyNam(new QNetworkAccessManager(this))
{
    m_directNam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
}

void PublishService::setTestEndpoints(const QString &wechatBaseUrl, const QString &xTweetUrl) {
    g_wechatBaseUrlOverride = wechatBaseUrl.trimmed();
    g_xTweetUrlOverride = xTweetUrl.trimmed();
}

int PublishService::estimateXTextLength(const QString &text) {
    // 近似 X/Twitter 计字规则：URL 固定计 23 字符，CJK 宽字符计 2，ASCII 计 1
    QString copy = text;
    static QRegularExpression reUrl(QStringLiteral("https?://\\S+"), QRegularExpression::CaseInsensitiveOption);
    int urlCount = 0;
    auto it = reUrl.globalMatch(copy);
    while (it.hasNext()) {
        it.next();
        ++urlCount;
    }
    copy.remove(reUrl);

    int len = urlCount * 23;
    for (const QChar ch : copy) {
        const ushort code = ch.unicode();
        if (code >= 0x1100) {
            len += 2;
        } else {
            len += 1;
        }
    }
    return len;
}

QString PublishService::truncateXText(const QString &text, int maxLen) {
    const QString trimmed = text.trimmed();
    if (estimateXTextLength(trimmed) <= maxLen) {
        return trimmed;
    }

    // 尽量保留文末 URL，只截断正文部分
    static QRegularExpression reUrl(QStringLiteral("(https?://\\S+)"), QRegularExpression::CaseInsensitiveOption);
    QString urlPart;
    QString bodyPart = trimmed;
    const auto m = reUrl.match(trimmed);
    if (m.hasMatch()) {
        urlPart = m.captured(1);
        bodyPart.remove(urlPart);
        bodyPart = bodyPart.trimmed();
    }

    const int reserved = urlPart.isEmpty() ? 3 : (23 + 4);
    const int budget = qMax(20, maxLen - reserved);
    QString acc;
    int used = 0;
    for (const QChar ch : bodyPart) {
        const int w = (ch.unicode() >= 0x1100) ? 2 : 1;
        if (used + w > budget) break;
        acc.append(ch);
        used += w;
    }
    acc = acc.trimmed();
    if (!acc.isEmpty() && bodyPart.length() > acc.length()) {
        acc += QStringLiteral("...");
    }
    return urlPart.isEmpty() ? acc : (acc + QStringLiteral("\n") + urlPart);
}

QString PublishService::markdownToWechatHtml(const QString &title, const QString &mdOrText, const QString &sourceUrl) {
    QStringList blocks;
    blocks.append(QStringLiteral(
        "<section style=\"font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,'PingFang SC','Microsoft YaHei',sans-serif;"
        "font-size:15px;line-height:1.75;color:#2c303a;padding:6px 2px;\">"));

    if (!title.trimmed().isEmpty()) {
        blocks.append(QStringLiteral(
            "<h2 style=\"font-size:20px;font-weight:700;color:#111827;border-left:4px solid #d97706;"
            "padding-left:10px;margin:8px 0 14px 0;\">%1</h2>")
            .arg(title.trimmed().toHtmlEscaped()));
    }

    const QStringList lines = mdOrText.split(QLatin1Char('\n'));
    bool inList = false;
    bool inCode = false;
    QStringList codeBuf;

    auto flushList = [&]() {
        if (inList) {
            blocks.append(QStringLiteral("</ul>"));
            inList = false;
        }
    };

    auto formatInline = [](const QString &raw) -> QString {
        QString escaped = raw.trimmed().toHtmlEscaped();
        static QRegularExpression reBold(QStringLiteral("\\*\\*(.+?)\\*\\*"));
        escaped.replace(reBold, QStringLiteral("<strong>\\1</strong>"));
        static QRegularExpression reCode(QStringLiteral("`([^`]+)`"));
        escaped.replace(reCode, QStringLiteral("<code style=\"background:#f3f4f6;padding:1px 4px;border-radius:3px;font-family:Consolas,monospace;\">\\1</code>"));
        return escaped;
    };

    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.startsWith(QStringLiteral("```"))) {
            flushList();
            if (!inCode) {
                inCode = true;
                codeBuf.clear();
            } else {
                blocks.append(QStringLiteral(
                    "<pre style=\"background:#0f172a;color:#e2e8f0;padding:12px;border-radius:6px;"
                    "font-family:Consolas,'Courier New',monospace;font-size:13px;overflow-x:auto;margin:10px 0;\">"
                    "<code>%1</code></pre>").arg(codeBuf.join(QStringLiteral("\n")).toHtmlEscaped()));
                inCode = false;
            }
            continue;
        }
        if (inCode) {
            codeBuf.append(rawLine);
            continue;
        }
        if (line.isEmpty() || line == QStringLiteral("---")) {
            flushList();
            continue;
        }
        if (line.startsWith(QStringLiteral("# "))) {
            flushList();
            blocks.append(QStringLiteral("<h3 style=\"font-size:17px;font-weight:700;color:#1f2937;margin:14px 0 8px 0;\">%1</h3>")
                              .arg(formatInline(line.mid(2))));
        } else if (line.startsWith(QStringLiteral("## ")) || line.startsWith(QStringLiteral("### "))) {
            flushList();
            const int skip = line.startsWith(QStringLiteral("### ")) ? 4 : 3;
            blocks.append(QStringLiteral("<h3 style=\"font-size:16px;font-weight:700;color:#b45309;margin:14px 0 8px 0;\">%1</h3>")
                              .arg(formatInline(line.mid(skip))));
        } else if (line.startsWith(QStringLiteral("> "))) {
            flushList();
            blocks.append(QStringLiteral(
                "<blockquote style=\"background:#fffbeb;border-left:3px solid #f59e0b;padding:8px 12px;"
                "margin:10px 0;color:#4b5563;border-radius:4px;\">%1</blockquote>")
                .arg(formatInline(line.mid(2))));
        } else if (line.startsWith(QStringLiteral("- ")) || line.startsWith(QStringLiteral("* "))) {
            if (!inList) {
                blocks.append(QStringLiteral("<ul style=\"padding-left:20px;margin:8px 0;\">"));
                inList = true;
            }
            blocks.append(QStringLiteral("<li style=\"margin:4px 0;\">%1</li>").arg(formatInline(line.mid(2))));
        } else {
            flushList();
            blocks.append(QStringLiteral("<p style=\"margin:8px 0;\">%1</p>").arg(formatInline(line)));
        }
    }
    flushList();

    if (!sourceUrl.trimmed().isEmpty()) {
        blocks.append(QStringLiteral(
            "<p style=\"margin:16px 0 6px 0;padding:10px 12px;background:#f3f4f6;border-radius:6px;font-size:13px;color:#374151;\">"
            "<strong>🔗 项目 / 原文地址（可复制访问）：</strong><br/>%1</p>")
            .arg(sourceUrl.trimmed().toHtmlEscaped()));
    }

    blocks.append(QStringLiteral(
        "<p style=\"margin-top:16px;font-size:12px;color:#9ca3af;\">"
        "由 GoldPriceBar 自动化 Agent 任务中心智能整理生成</p></section>"));
    return blocks.join(QStringLiteral("\n"));
}

QVariantMap PublishService::buildFallbackDrafts(const QVariantMap &item) {
    const QString title = item.value(QStringLiteral("title")).toString().trimmed();
    const QString url = item.value(QStringLiteral("url")).toString().trimmed();
    const QString lang = item.value(QStringLiteral("language")).toString().trimmed();
    const int stars = item.value(QStringLiteral("stars")).toInt();
    const QString summary = item.value(QStringLiteral("summary")).toString().trimmed();
    const QString rawBody = item.value(QStringLiteral("rawContent")).toString().trimmed();

    const QString cleanTitle = title.isEmpty() ? QStringLiteral("技术精选分享") : title;
    const QString descBase = summary.isEmpty() ? rawBody.left(180) : summary;

    // 1. 微信公众号
    QVariantMap wechat;
    const QString wxTitle = stars > 0
                                ? QStringLiteral("【本周高热开源】%1：★%2 到底强在哪？").arg(cleanTitle).arg(stars)
                                : cleanTitle;
    wechat[QStringLiteral("title")] = wxTitle.left(60);
    wechat[QStringLiteral("desc")] = descBase.left(115);
    QStringList wxMd;
    wxMd << QStringLiteral("## 核心亮点速览\n");
    if (stars > 0 || !lang.isEmpty()) {
        wxMd << QStringLiteral("- **项目热度**：★ %1 | **开发语言**：%2")
                    .arg(stars)
                    .arg(lang.isEmpty() ? QStringLiteral("跨语言") : lang);
    }
    if (!descBase.isEmpty()) {
        wxMd << QStringLiteral("> %1\n").arg(descBase);
    }
    if (!rawBody.isEmpty() && rawBody != descBase) {
        wxMd << QStringLiteral("## 详细内容拆解\n");
        wxMd << rawBody;
    }
    wechat[QStringLiteral("body")] = wxMd.join(QStringLiteral("\n"));

    // 2. X (Twitter)
    QVariantMap x;
    QStringList xParts;
    xParts << QStringLiteral("🔥 %1").arg(cleanTitle);
    if (stars > 0) xParts << QStringLiteral("(★%1 %2)").arg(stars).arg(lang);
    const QString xTextRaw = QStringLiteral("%1\n\n%2\n\n%3 #OpenSource #GitHub")
                                 .arg(xParts.join(QLatin1Char(' ')), descBase.left(90), url);
    x[QStringLiteral("title")] = cleanTitle;
    x[QStringLiteral("desc")] = truncateXText(xTextRaw, 280);
    x[QStringLiteral("body")] = x[QStringLiteral("desc")];

    // 3. 今日头条
    QVariantMap toutiao;
    toutiao[QStringLiteral("title")] = stars > 0
                                           ? QStringLiteral("GitHub 爆火开源项目 %1（%2 星）：功能拆解与实战价值").arg(cleanTitle).arg(stars)
                                           : cleanTitle;
    toutiao[QStringLiteral("desc")] = QStringLiteral("一句话看懂 %1：%2").arg(cleanTitle, descBase.left(110));
    QStringList ttBody;
    ttBody << QStringLiteral("最近值得关注的开源项目/技术专题：%1").arg(cleanTitle);
    if (stars > 0) ttBody << QStringLiteral("当前 GitHub 热度：★ %1 | 主力语言：%2").arg(stars).arg(lang);
    ttBody << QStringLiteral("\n【核心功能与价值】\n%1").arg(descBase);
    if (!rawBody.isEmpty() && rawBody != descBase) {
        ttBody << QStringLiteral("\n【补充细节】\n%1").arg(rawBody);
    }
    if (!url.isEmpty()) {
        ttBody << QStringLiteral("\n【项目地址】%1").arg(url);
    }
    toutiao[QStringLiteral("body")] = ttBody.join(QStringLiteral("\n"));

    // 4. 抖音图文
    QVariantMap douyin;
    douyin[QStringLiteral("title")] = cleanTitle.left(20);
    QStringList dyTags;
    dyTags << QStringLiteral("#开源项目") << QStringLiteral("#GitHub") << QStringLiteral("#程序员");
    if (!lang.isEmpty()) {
        QString cleanLang = lang;
        cleanLang.remove(QLatin1Char(' '));
        dyTags << QStringLiteral("#%1").arg(cleanLang);
    }
    douyin[QStringLiteral("tags")] = dyTags.join(QLatin1Char(' '));
    douyin[QStringLiteral("desc")] = QStringLiteral("本周高热开源推荐：%1！%2 %3")
                                         .arg(cleanTitle, descBase.left(95), douyin[QStringLiteral("tags")].toString());
    QStringList slides;
    slides << QStringLiteral("🔥 今日开源雷达：%1").arg(cleanTitle);
    slides << QStringLiteral("📌 核心功能：%1").arg(descBase.left(140));
    slides << QStringLiteral("🔗 获取路径：%1").arg(url.isEmpty() ? QStringLiteral("见任务中心归档") : url);
    douyin[QStringLiteral("slides")] = slides;
    douyin[QStringLiteral("body")] = slides.join(QStringLiteral("\n\n"));

    QVariantMap out;
    out[QStringLiteral("wechat")] = wechat;
    out[QStringLiteral("x")] = x;
    out[QStringLiteral("toutiao")] = toutiao;
    out[QStringLiteral("douyin")] = douyin;
    return out;
}

QVariantMap PublishService::parseMultiPlatformDraftsJson(const QString &llmText, const QVariantMap &fallbackDrafts) {
    QVariantMap result = fallbackDrafts;
    const QString jsonStr = extractJsonObjectFromText(llmText);
    if (jsonStr.isEmpty()) return result;

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        return result;
    }

    const QJsonObject root = doc.object();
    auto mergePlatform = [&](const QString &key) {
        if (!root.contains(key) || !root.value(key).isObject()) return;
        const QJsonObject src = root.value(key).toObject();
        QVariantMap dst = result.value(key).toMap();
        if (src.contains(QStringLiteral("title")) && !src.value(QStringLiteral("title")).toString().trimmed().isEmpty()) {
            dst[QStringLiteral("title")] = src.value(QStringLiteral("title")).toString().trimmed();
        }
        QString desc = src.value(QStringLiteral("desc")).toString().trimmed();
        if (desc.isEmpty()) desc = src.value(QStringLiteral("digest")).toString().trimmed();
        if (desc.isEmpty()) desc = src.value(QStringLiteral("text")).toString().trimmed();
        if (!desc.isEmpty()) {
            dst[QStringLiteral("desc")] = (key == QStringLiteral("x")) ? truncateXText(desc, 280) : desc;
        }

        QString body = src.value(QStringLiteral("body")).toString().trimmed();
        if (body.isEmpty()) body = src.value(QStringLiteral("html_body")).toString().trimmed();
        if (body.isEmpty()) body = src.value(QStringLiteral("text")).toString().trimmed();
        if (!body.isEmpty()) {
            dst[QStringLiteral("body")] = (key == QStringLiteral("x")) ? truncateXText(body, 280) : body;
        } else if (key == QStringLiteral("x") && !desc.isEmpty()) {
            dst[QStringLiteral("body")] = dst[QStringLiteral("desc")];
        }

        if (src.contains(QStringLiteral("tags"))) {
            if (src.value(QStringLiteral("tags")).isArray()) {
                QStringList tList;
                for (const QJsonValue &tv : src.value(QStringLiteral("tags")).toArray()) {
                    QString s = tv.toString().trimmed();
                    if (s.isEmpty()) continue;
                    if (!s.startsWith(QLatin1Char('#'))) s.prepend(QLatin1Char('#'));
                    tList.append(s);
                }
                if (!tList.isEmpty()) dst[QStringLiteral("tags")] = tList.join(QLatin1Char(' '));
            } else if (!src.value(QStringLiteral("tags")).toString().trimmed().isEmpty()) {
                dst[QStringLiteral("tags")] = src.value(QStringLiteral("tags")).toString().trimmed();
            }
        }

        if (src.contains(QStringLiteral("slides")) && src.value(QStringLiteral("slides")).isArray()) {
            QStringList sl;
            for (const QJsonValue &sv : src.value(QStringLiteral("slides")).toArray()) {
                const QString s = sv.toString().trimmed();
                if (!s.isEmpty()) sl.append(s);
            }
            if (!sl.isEmpty()) {
                dst[QStringLiteral("slides")] = sl;
                if (body.isEmpty()) dst[QStringLiteral("body")] = sl.join(QStringLiteral("\n\n"));
            }
        }
        result[key] = dst;
    };

    mergePlatform(QStringLiteral("wechat"));
    mergePlatform(QStringLiteral("x"));
    mergePlatform(QStringLiteral("toutiao"));
    mergePlatform(QStringLiteral("douyin"));
    return result;
}

void PublishService::generatePlatformDrafts(const QString &requestId, const QVariantMap &item) {
    const QVariantMap fallback = buildFallbackDrafts(item);
    if (AgentAiService::instance().defaultApiKey().isEmpty()) {
        emit draftsGenerated(requestId, true, fallback,
                             QStringLiteral("未配置大模型 API Key，已使用本地智能模板生成各平台描述与文案。"));
        return;
    }

    const QString sysPrompt = QStringLiteral(
        "你是精通技术新媒体的内容运营专家。请严格基于用户提供的条目元数据与摘要，为微信公众号、X(Twitter)、今日头条、抖音图文四个平台一次性编写高质量发布内容与自动描述。\n"
        "严格要求：\n"
        "1. 严禁编造素材中未出现的功能、数据或链接；\n"
        "2. wechat: title(<=32字), desc(公众号摘要<=110字), body(Markdown结构化长文，含亮点/场景/原项目地址)；\n"
        "3. x: text(必须<=240等效英文字符，中文算2字符，末尾保留原URL与2~3个英文#标签)；\n"
        "4. toutiao: title(资讯吸引力标题<=30字), desc(微头条导语描述<=150字), body(适合头条阅读的清晰正文)；\n"
        "5. douyin: title(首图大标题<=18字), desc(作品简介<=140字，含3~5个#标签), slides(3条适合竖版图文卡片展示的精炼要点数组)；\n"
        "6. 必须且仅输出合法 JSON 对象，格式如下：\n"
        "{\"wechat\":{\"title\":\"\",\"desc\":\"\",\"body\":\"\"},"
        "\"x\":{\"text\":\"\"},"
        "\"toutiao\":{\"title\":\"\",\"desc\":\"\",\"body\":\"\"},"
        "\"douyin\":{\"title\":\"\",\"desc\":\"\",\"tags\":[\"#开源项目\"],\"slides\":[\"\",\"\",\"\"]}}"
    );

    const QString userPrompt = QStringLiteral(
        "条目类型: %1\n标题/项目名: %2\n链接: %3\n语言: %4\nStars: %5\n核心摘要: %6\n补充详情: %7")
        .arg(item.value(QStringLiteral("sourceType")).toString(),
             item.value(QStringLiteral("title")).toString(),
             item.value(QStringLiteral("url")).toString(),
             item.value(QStringLiteral("language")).toString(),
             QString::number(item.value(QStringLiteral("stars")).toInt()),
             item.value(QStringLiteral("summary")).toString(),
             item.value(QStringLiteral("rawContent")).toString().left(1600));

    AgentAiService::instance().sendCompletion(
        sysPrompt, userPrompt, this,
        [this, requestId, fallback](bool ok, const QString &textOrErr, const QString &prov, const QString &mdl) {
            if (ok) {
                const QVariantMap parsed = parseMultiPlatformDraftsJson(textOrErr, fallback);
                emit draftsGenerated(requestId, true, parsed,
                                     QStringLiteral("已由 %1 (%2) 自动编写四平台专属描述与文案").arg(prov, mdl));
            } else {
                Logger::warn(QStringLiteral("PublishService AI draft generation failed: %1").arg(textOrErr));
                emit draftsGenerated(requestId, true, fallback,
                                     QStringLiteral("AI 生成失败（%1），已降级为本地模板文案").arg(textOrErr));
            }
        },
        QString(), QString(), QString(), QString(), 40000);
}

QStringList PublishService::renderVisualCards(const QVariantMap &item,
                                              const QVariantMap &douyinDraft,
                                              QString &outWechatCoverPath,
                                              QString *outDirPath) const
{
    const QString title = item.value(QStringLiteral("title")).toString().trimmed();
    const QString url = item.value(QStringLiteral("url")).toString().trimmed();
    const QString lang = item.value(QStringLiteral("language")).toString().trimmed();
    const int stars = item.value(QStringLiteral("stars")).toInt();
    const QString desc = douyinDraft.value(QStringLiteral("desc")).toString().trimmed();

    QStringList slides = douyinDraft.value(QStringLiteral("slides")).toStringList();
    if (slides.isEmpty()) {
        const QString dyBody = douyinDraft.value(QStringLiteral("body")).toString().trimmed();
        if (!dyBody.isEmpty()) {
            slides = dyBody.split(QStringLiteral("\n\n"), Qt::SkipEmptyParts);
        }
    }
    if (slides.isEmpty()) {
        slides << QStringLiteral("🔥 本周高热开源精选：%1").arg(title)
               << (desc.isEmpty() ? item.value(QStringLiteral("summary")).toString() : desc)
               << (url.isEmpty() ? QStringLiteral("由 GoldPriceBar Agent 自动整理") : QStringLiteral("GitHub 地址：\n%1").arg(url));
    }

    const QString folderName = QStringLiteral("%1_%2")
                                   .arg(sanitizeFolderSlug(title),
                                        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")));
    const QString dirPath = QDir(AgentService::instance().publishCardsDir()).filePath(folderName);
    QDir().mkpath(dirPath);
    if (outDirPath) *outDirPath = dirPath;

    // 1. 微信公众号横版封面 (900 x 383)
    outWechatCoverPath = QDir(dirPath).filePath(QStringLiteral("wechat_cover.png"));
    {
        QImage cover(900, 383, QImage::Format_ARGB32);
        QPainter p(&cover);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        QLinearGradient bg(0, 0, 900, 383);
        bg.setColorAt(0.0, QColor(QStringLiteral("#141622")));
        bg.setColorAt(1.0, QColor(QStringLiteral("#1E2438")));
        p.fillRect(cover.rect(), bg);

        p.setPen(QPen(QColor(QStringLiteral("#E5B842")), 3));
        p.drawLine(48, 52, 160, 52);

        drawWrappedText(p, QRect(48, 66, 800, 36), QStringLiteral("GOLDPRICEBAR · AGENT TECH RADAR"),
                        QColor(QStringLiteral("#E5B842")), QFont(QStringLiteral("Microsoft YaHei UI"), 13, QFont::Bold));

        const QString displayTitle = douyinDraft.value(QStringLiteral("title")).toString().trimmed().isEmpty()
                                         ? title
                                         : douyinDraft.value(QStringLiteral("title")).toString().trimmed();
        drawWrappedText(p, QRect(48, 122, 804, 150), displayTitle,
                        QColor(QStringLiteral("#FFFFFF")), QFont(QStringLiteral("Microsoft YaHei UI"), 30, QFont::Bold));

        QString metaLine;
        if (stars > 0) metaLine += QStringLiteral("★ %1 Stars").arg(stars);
        if (!lang.isEmpty()) metaLine += (metaLine.isEmpty() ? QString() : QStringLiteral("   ·   ")) + lang;
        if (!url.isEmpty()) metaLine += (metaLine.isEmpty() ? QString() : QStringLiteral("   ·   ")) + url;
        drawWrappedText(p, QRect(48, 305, 804, 44), metaLine,
                        QColor(QStringLiteral("#93C5FD")), QFont(QStringLiteral("Consolas"), 14));

        cover.save(outWechatCoverPath, "PNG");
    }

    // 2. 抖音/头条竖版高清图文卡片 (1080 x 1440)
    QStringList cardPaths;
    const int totalSlides = qBound(1, slides.size(), 5);
    for (int i = 0; i < totalSlides; ++i) {
        const QString cardPath = QDir(dirPath).filePath(QStringLiteral("card_%1.png").arg(i + 1));
        QImage img(1080, 1440, QImage::Format_ARGB32);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::TextAntialiasing, true);

        QLinearGradient bg(0, 0, 1080, 1440);
        bg.setColorAt(0.0, QColor(QStringLiteral("#11131C")));
        bg.setColorAt(1.0, QColor(QStringLiteral("#1B2133")));
        p.fillRect(img.rect(), bg);

        // 顶部金色标签栏
        QPainterPath pill;
        pill.addRoundedRect(72, 88, 360, 56, 28, 28);
        p.fillPath(pill, QColor(QStringLiteral("#2D2512")));
        p.setPen(QPen(QColor(QStringLiteral("#E5B842")), 2));
        p.drawPath(pill);
        drawWrappedText(p, QRect(72, 88, 360, 56),
                        QStringLiteral("AGENT 精选 · %1 / %2").arg(i + 1).arg(totalSlides),
                        QColor(QStringLiteral("#FFD700")), QFont(QStringLiteral("Microsoft YaHei UI"), 20, QFont::Bold),
                        Qt::AlignCenter);

        // 主标题
        drawWrappedText(p, QRect(72, 185, 936, 200), title,
                        QColor(QStringLiteral("#FFFFFF")), QFont(QStringLiteral("Microsoft YaHei UI"), 38, QFont::Bold));

        // 热度徽章行
        QString badgeStr;
        if (stars > 0) badgeStr += QStringLiteral("★ %1").arg(stars);
        if (!lang.isEmpty()) badgeStr += (badgeStr.isEmpty() ? QString() : QStringLiteral("   |   ")) + lang;
        if (!badgeStr.isEmpty()) {
            drawWrappedText(p, QRect(72, 390, 936, 54), badgeStr,
                            QColor(QStringLiteral("#6EE7B7")), QFont(QStringLiteral("Microsoft YaHei UI"), 24, QFont::Bold));
        }

        // 中央内容卡片
        QPainterPath box;
        box.addRoundedRect(72, 480, 936, 730, 24, 24);
        p.fillPath(box, QColor(QStringLiteral("#181C2B")));
        p.setPen(QPen(QColor(QStringLiteral("#334155")), 2));
        p.drawPath(box);

        drawWrappedText(p, QRect(116, 535, 848, 620), slides.at(i),
                        QColor(QStringLiteral("#E2E8F0")), QFont(QStringLiteral("Microsoft YaHei UI"), 30));

        // 页脚链接
        drawWrappedText(p, QRect(72, 1270, 936, 100),
                        url.isEmpty() ? QStringLiteral("GoldPriceBar 自动化 Agent 任务中心") : url,
                        QColor(QStringLiteral("#93C5FD")), QFont(QStringLiteral("Consolas"), 20));

        img.save(cardPath, "PNG");
        cardPaths.append(cardPath);
    }

    return cardPaths;
}

QByteArray PublishService::buildOAuth1AuthorizationHeader(const QString &httpMethod,
                                                        const QUrl &url,
                                                        const QString &consumerKey,
                                                        const QString &consumerSecret,
                                                        const QString &token,
                                                        const QString &tokenSecret,
                                                        const QString &nonce,
                                                        const QString &timestamp)
{
    const QString effNonce = nonce.isEmpty()
                                 ? QUuid::createUuid().toString(QUuid::WithoutBraces).remove(QLatin1Char('-'))
                                 : nonce;
    const QString effTs = timestamp.isEmpty()
                              ? QString::number(QDateTime::currentSecsSinceEpoch())
                              : timestamp;

    std::map<QByteArray, QByteArray> oauthParams;
    oauthParams["oauth_consumer_key"] = rfc3986Encode(consumerKey);
    oauthParams["oauth_nonce"] = rfc3986Encode(effNonce);
    oauthParams["oauth_signature_method"] = "HMAC-SHA1";
    oauthParams["oauth_timestamp"] = rfc3986Encode(effTs);
    oauthParams["oauth_token"] = rfc3986Encode(token);
    oauthParams["oauth_version"] = "1.0";

    // 将 URL query 参数一并纳入签名基串
    std::multimap<QByteArray, QByteArray> allParams;
    for (const auto &kv : oauthParams) {
        allParams.emplace(kv.first, kv.second);
    }
    const QUrlQuery uq(url);
    for (const auto &item : uq.queryItems(QUrl::FullyDecoded)) {
        allParams.emplace(rfc3986Encode(item.first), rfc3986Encode(item.second));
    }

    QList<QByteArray> paramPairs;
    for (const auto &kv : allParams) {
        paramPairs.append(kv.first + "=" + kv.second);
    }
    const QByteArray paramString = paramPairs.join('&');

    QUrl baseUrl(url);
    baseUrl.setQuery(QUrlQuery());
    const QByteArray baseString = httpMethod.toUpper().toUtf8() + "&"
                                  + rfc3986Encode(baseUrl.toString(QUrl::RemoveFragment)) + "&"
                                  + QUrl::toPercentEncoding(QString::fromUtf8(paramString), QByteArray("-._~"));

    const QByteArray signingKey = rfc3986Encode(consumerSecret) + "&" + rfc3986Encode(tokenSecret);
    const QByteArray signature = QMessageAuthenticationCode::hash(baseString, signingKey, QCryptographicHash::Sha1).toBase64();

    oauthParams["oauth_signature"] = QUrl::toPercentEncoding(QString::fromUtf8(signature), QByteArray("-._~"));

    QList<QByteArray> headerPairs;
    for (const auto &kv : oauthParams) {
        headerPairs.append(kv.first + "=\"" + kv.second + "\"");
    }
    return "OAuth " + headerPairs.join(", ");
}

void PublishService::publishToPlatforms(const QString &requestId,
                                          const QVariantMap &item,
                                          const QVariantMap &draftsByPlatform,
                                          const QStringList &platforms,
                                          const QString &modeOverride)
{
    for (const QString &rawPlat : platforms) {
        const QString plat = rawPlat.trimmed().toLower();
        if (plat.isEmpty()) continue;

        const QVariantMap draft = draftsByPlatform.value(plat).toMap();
        const QVariantMap cfg = AgentService::instance().getPublishConfig(plat);
        QString mode = modeOverride.trimmed().toLower();
        if (mode.isEmpty()) {
            mode = cfg.value(QStringLiteral("defaultMode"),
                             (plat == QStringLiteral("x")) ? QStringLiteral("publish") : QStringLiteral("draft")).toString();
        }

        if (plat == QStringLiteral("wechat")) {
            publishToWechat(requestId, item, draft, mode);
        } else if (plat == QStringLiteral("x")) {
            publishToX(requestId, item, draft, mode);
        } else if (plat == QStringLiteral("toutiao") || plat == QStringLiteral("douyin")) {
            publishViaRpaOrAssist(requestId, plat, item, draft, mode);
        } else {
            emit platformPublishFinished(requestId, plat, false, QStringLiteral("FAILED"),
                                         QStringLiteral("不支持的发布平台: %1").arg(plat), QString());
        }
    }
}

void PublishService::publishToWechat(const QString &requestId,
                                     const QVariantMap &item,
                                     const QVariantMap &draft,
                                     const QString &mode)
{
    const QVariantMap cfg = AgentService::instance().getPublishConfig(QStringLiteral("wechat"));
    const QString appId = cfg.value(QStringLiteral("appId")).toString().trimmed();
    const QString appSecret = cfg.value(QStringLiteral("appSecret")).toString().trimmed();
    const QString author = cfg.value(QStringLiteral("author"), QStringLiteral("GoldPriceBar Agent")).toString().trimmed();
    const QString presetThumbId = cfg.value(QStringLiteral("thumbMediaId")).toString().trimmed();

    if (appId.isEmpty() || appSecret.isEmpty()) {
        const QString err = QStringLiteral("未配置微信公众号 AppID / AppSecret，请先在平台凭据设置中填写。");
        recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("FAILED"), QString(), err);
        emit platformPublishFinished(requestId, QStringLiteral("wechat"), false, QStringLiteral("FAILED"), err, QString());
        return;
    }

    ensureWechatAccessToken(appId, appSecret, [this, requestId, item, draft, mode, presetThumbId, author](bool ok, const QString &tokenOrErr) {
        if (!ok) {
            recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("FAILED"), QString(), tokenOrErr);
            emit platformPublishFinished(requestId, QStringLiteral("wechat"), false, QStringLiteral("FAILED"), tokenOrErr, QString());
            return;
        }

        if (!presetThumbId.isEmpty()) {
            submitWechatDraft(requestId, item, draft, mode, tokenOrErr, presetThumbId, author);
            return;
        }

        QString coverPath;
        renderVisualCards(item, QVariantMap(), coverPath);
        uploadWechatCoverImage(tokenOrErr, coverPath, [this, requestId, item, draft, mode, tokenOrErr, author](bool upOk, const QString &mediaIdOrErr) {
            if (!upOk) {
                recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("FAILED"), QString(), mediaIdOrErr);
                emit platformPublishFinished(requestId, QStringLiteral("wechat"), false, QStringLiteral("FAILED"), mediaIdOrErr, QString());
                return;
            }
            submitWechatDraft(requestId, item, draft, mode, tokenOrErr, mediaIdOrErr, author);
        });
    });
}

void PublishService::ensureWechatAccessToken(const QString &appId,
                                             const QString &appSecret,
                                             std::function<void(bool ok, const QString &tokenOrErr)> callback)
{
    if (m_cachedWechatAppId == appId &&
        !m_cachedWechatToken.isEmpty() &&
        m_cachedWechatTokenExpiresAt.isValid() &&
        QDateTime::currentDateTime() < m_cachedWechatTokenExpiresAt) {
        callback(true, m_cachedWechatToken);
        return;
    }

    const QString base = g_wechatBaseUrlOverride.isEmpty()
                             ? QStringLiteral("https://api.weixin.qq.com")
                             : g_wechatBaseUrlOverride;
    QUrl url(base + QStringLiteral("/cgi-bin/token"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("client_credential"));
    uq.addQueryItem(QStringLiteral("appid"), appId);
    uq.addQueryItem(QStringLiteral("secret"), appSecret);
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setTransferTimeout(15000);
    QNetworkReply *reply = m_directNam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, appId, callback]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (err != QNetworkReply::NoError && body.isEmpty()) {
            callback(false, QStringLiteral("获取微信 access_token 失败: %1").arg(errStr));
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(body);
        const QJsonObject obj = doc.object();
        const QString token = obj.value(QStringLiteral("access_token")).toString().trimmed();
        if (token.isEmpty()) {
            const int errcode = obj.value(QStringLiteral("errcode")).toInt(-1);
            const QString errmsg = obj.value(QStringLiteral("errmsg")).toString();
            callback(false, QStringLiteral("微信鉴权错误 (code %1): %2").arg(errcode).arg(errmsg.isEmpty() ? errStr : errmsg));
            return;
        }
        const int expiresIn = qMax(180, obj.value(QStringLiteral("expires_in")).toInt(7200));
        m_cachedWechatAppId = appId;
        m_cachedWechatToken = token;
        m_cachedWechatTokenExpiresAt = QDateTime::currentDateTime().addSecs(expiresIn - 120);
        callback(true, token);
    });
}

void PublishService::uploadWechatCoverImage(const QString &accessToken,
                                            const QString &coverPath,
                                            std::function<void(bool ok, const QString &mediaIdOrErr)> callback)
{
    auto *file = new QFile(coverPath);
    if (!file->open(QIODevice::ReadOnly)) {
        delete file;
        callback(false, QStringLiteral("无法读取生成的公众号封面图: %1").arg(coverPath));
        return;
    }

    auto *multiPart = new QHttpMultiPart(QHttpMultiPart::FormDataType);
    QHttpPart imagePart;
    imagePart.setHeader(QNetworkRequest::ContentTypeHeader, QVariant(QStringLiteral("image/png")));
    imagePart.setHeader(QNetworkRequest::ContentDispositionHeader, QVariant(QStringLiteral("form-data; name=\"media\"; filename=\"cover.png\"")));
    imagePart.setBodyDevice(file);
    file->setParent(multiPart);
    multiPart->append(imagePart);

    const QString base = g_wechatBaseUrlOverride.isEmpty()
                             ? QStringLiteral("https://api.weixin.qq.com")
                             : g_wechatBaseUrlOverride;
    QUrl url(base + QStringLiteral("/cgi-bin/material/add_material"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("access_token"), accessToken);
    uq.addQueryItem(QStringLiteral("type"), QStringLiteral("image"));
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setTransferTimeout(20000);
    QNetworkReply *reply = m_directNam->post(req, multiPart);
    multiPart->setParent(reply);

    connect(reply, &QNetworkReply::finished, this, [reply, callback]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (err != QNetworkReply::NoError && body.isEmpty()) {
            callback(false, QStringLiteral("上传微信封面素材失败: %1").arg(errStr));
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        const QString mediaId = obj.value(QStringLiteral("media_id")).toString().trimmed();
        if (mediaId.isEmpty()) {
            callback(false, QStringLiteral("上传微信封面素材报错 (code %1): %2")
                                .arg(obj.value(QStringLiteral("errcode")).toInt(-1))
                                .arg(obj.value(QStringLiteral("errmsg")).toString(errStr)));
            return;
        }
        callback(true, mediaId);
    });
}

void PublishService::submitWechatDraft(const QString &requestId,
                                       const QVariantMap &item,
                                       const QVariantMap &draft,
                                       const QString &mode,
                                       const QString &accessToken,
                                       const QString &thumbMediaId,
                                       const QString &author)
{
    const QString title = draft.value(QStringLiteral("title")).toString().trimmed().left(64);
    const QString desc = draft.value(QStringLiteral("desc")).toString().trimmed().left(120);
    const QString rawBody = draft.value(QStringLiteral("body")).toString().trimmed();
    const QString sourceUrl = item.value(QStringLiteral("url")).toString().trimmed();
    const QString htmlBody = rawBody.startsWith(QStringLiteral("<section"))
                                 ? rawBody
                                 : markdownToWechatHtml(title, rawBody, sourceUrl);

    QJsonObject article;
    article.insert(QStringLiteral("title"), title.isEmpty() ? item.value(QStringLiteral("title")).toString() : title);
    article.insert(QStringLiteral("author"), author.left(16));
    article.insert(QStringLiteral("digest"), desc);
    article.insert(QStringLiteral("content"), htmlBody);
    if (!sourceUrl.isEmpty()) {
        article.insert(QStringLiteral("content_source_url"), sourceUrl);
    }
    article.insert(QStringLiteral("thumb_media_id"), thumbMediaId);
    article.insert(QStringLiteral("need_open_comment"), 1);
    article.insert(QStringLiteral("only_fans_can_comment"), 0);

    QJsonArray articles;
    articles.append(article);
    QJsonObject payload;
    payload.insert(QStringLiteral("articles"), articles);

    const QString base = g_wechatBaseUrlOverride.isEmpty()
                             ? QStringLiteral("https://api.weixin.qq.com")
                             : g_wechatBaseUrlOverride;
    QUrl url(base + QStringLiteral("/cgi-bin/draft/add"));
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("access_token"), accessToken);
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(20000);
    QNetworkReply *reply = m_directNam->post(req, QJsonDocument(payload).toJson(QJsonDocument::Compact));

    connect(reply, &QNetworkReply::finished, this, [this, reply, requestId, item, draft, mode, accessToken, base]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (err != QNetworkReply::NoError && body.isEmpty()) {
            const QString msg = QStringLiteral("提交微信草稿箱失败: %1").arg(errStr);
            recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("FAILED"), QString(), msg);
            emit platformPublishFinished(requestId, QStringLiteral("wechat"), false, QStringLiteral("FAILED"), msg, QString());
            return;
        }
        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        const QString mediaId = obj.value(QStringLiteral("media_id")).toString().trimmed();
        if (mediaId.isEmpty()) {
            const QString msg = QStringLiteral("微信草稿箱返回错误 (code %1): %2")
                                    .arg(obj.value(QStringLiteral("errcode")).toInt(-1))
                                    .arg(obj.value(QStringLiteral("errmsg")).toString(errStr));
            recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("FAILED"), QString(), msg);
            emit platformPublishFinished(requestId, QStringLiteral("wechat"), false, QStringLiteral("FAILED"), msg, QString());
            return;
        }

        if (mode != QStringLiteral("publish")) {
            const QString msg = QStringLiteral("已成功保存至微信公众号草稿箱 (media_id: %1)").arg(mediaId);
            recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("DRAFT"), mediaId, QString());
            emit platformPublishFinished(requestId, QStringLiteral("wechat"), true, QStringLiteral("DRAFT"), msg, mediaId);
            return;
        }

        // 若用户选择了直接发布，继续调用 freepublish/submit
        QUrl pubUrl(base + QStringLiteral("/cgi-bin/freepublish/submit"));
        QUrlQuery puq;
        puq.addQueryItem(QStringLiteral("access_token"), accessToken);
        pubUrl.setQuery(puq);

        QNetworkRequest pubReq(pubUrl);
        pubReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        pubReq.setTransferTimeout(20000);
        const QByteArray pubPayload = QJsonDocument(QJsonObject{{QStringLiteral("media_id"), mediaId}}).toJson(QJsonDocument::Compact);
        QNetworkReply *pubReply = m_directNam->post(pubReq, pubPayload);
        connect(pubReply, &QNetworkReply::finished, this, [this, pubReply, requestId, item, draft, mode, mediaId]() {
            const QByteArray pBody = pubReply->readAll();
            const QString pErr = pubReply->errorString();
            pubReply->deleteLater();
            const QJsonObject pObj = QJsonDocument::fromJson(pBody).object();
            const int code = pObj.value(QStringLiteral("errcode")).toInt(0);
            if (code == 0 && !pBody.isEmpty()) {
                const QString pubId = pObj.value(QStringLiteral("publish_id")).toString(mediaId);
                const QString msg = QStringLiteral("已提交微信公众号发布任务 (publish_id: %1)").arg(pubId);
                recordResult(item, QStringLiteral("wechat"), mode, draft, QStringLiteral("SUCCESS"), pubId, QString());
                emit platformPublishFinished(requestId, QStringLiteral("wechat"), true, QStringLiteral("SUCCESS"), msg, pubId);
            } else {
                const QString msg = QStringLiteral("草稿已保存(media_id: %1)，但直接发布接口受限 (code %2: %3)")
                                        .arg(mediaId).arg(code).arg(pObj.value(QStringLiteral("errmsg")).toString(pErr));
                recordResult(item, QStringLiteral("wechat"), QStringLiteral("draft"), draft, QStringLiteral("DRAFT"), mediaId, msg);
                emit platformPublishFinished(requestId, QStringLiteral("wechat"), true, QStringLiteral("DRAFT"), msg, mediaId);
            }
        });
    });
}

void PublishService::publishToX(const QString &requestId,
                                const QVariantMap &item,
                                const QVariantMap &draft,
                                const QString &mode)
{
    const QVariantMap cfg = AgentService::instance().getPublishConfig(QStringLiteral("x"));
    const QString authMode = cfg.value(QStringLiteral("authMode"), QStringLiteral("oauth1")).toString().trimmed();
    const QString bearer = cfg.value(QStringLiteral("bearerToken")).toString().trimmed();
    const QString apiKey = cfg.value(QStringLiteral("apiKey")).toString().trimmed();
    const QString apiSecret = cfg.value(QStringLiteral("apiSecret")).toString().trimmed();
    const QString accessToken = cfg.value(QStringLiteral("accessToken")).toString().trimmed();
    const QString accessSecret = cfg.value(QStringLiteral("accessTokenSecret")).toString().trimmed();

    QString tweetText = draft.value(QStringLiteral("desc")).toString().trimmed();
    if (tweetText.isEmpty()) tweetText = draft.value(QStringLiteral("body")).toString().trimmed();
    tweetText = truncateXText(tweetText, 280);
    if (tweetText.isEmpty()) {
        const QString err = QStringLiteral("推文内容不能为空");
        recordResult(item, QStringLiteral("x"), mode, draft, QStringLiteral("FAILED"), QString(), err);
        emit platformPublishFinished(requestId, QStringLiteral("x"), false, QStringLiteral("FAILED"), err, QString());
        return;
    }

    const QUrl url(g_xTweetUrlOverride.isEmpty()
                       ? QStringLiteral("https://api.twitter.com/2/tweets")
                       : g_xTweetUrlOverride);

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(20000);

    if (authMode == QStringLiteral("oauth2_bearer") && !bearer.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearer.toUtf8());
    } else if (!apiKey.isEmpty() && !apiSecret.isEmpty() && !accessToken.isEmpty() && !accessSecret.isEmpty()) {
        req.setRawHeader("Authorization", buildOAuth1AuthorizationHeader(QStringLiteral("POST"), url, apiKey, apiSecret, accessToken, accessSecret));
    } else if (!bearer.isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearer.toUtf8());
    } else {
        const QString err = QStringLiteral("未配置 X (Twitter) API 凭据（请填写 OAuth 1.0a 4项密钥或 OAuth 2.0 User Token）。");
        recordResult(item, QStringLiteral("x"), mode, draft, QStringLiteral("FAILED"), QString(), err);
        emit platformPublishFinished(requestId, QStringLiteral("x"), false, QStringLiteral("FAILED"), err, QString());
        return;
    }

    const QByteArray payload = QJsonDocument(QJsonObject{{QStringLiteral("text"), tweetText}}).toJson(QJsonDocument::Compact);
    QNetworkReply *reply = m_proxyNam->post(req, payload);

    connect(reply, &QNetworkReply::finished, this, [this, reply, requestId, item, draft, mode]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (err != QNetworkReply::NoError && body.isEmpty()) {
            const QString msg = QStringLiteral("X 发推网络请求失败: %1 (HTTP %2，请检查代理)").arg(errStr).arg(httpStatus);
            recordResult(item, QStringLiteral("x"), mode, draft, QStringLiteral("FAILED"), QString(), msg);
            emit platformPublishFinished(requestId, QStringLiteral("x"), false, QStringLiteral("FAILED"), msg, QString());
            return;
        }

        const QJsonObject obj = QJsonDocument::fromJson(body).object();
        const QJsonObject dataObj = obj.value(QStringLiteral("data")).toObject();
        const QString tweetId = dataObj.value(QStringLiteral("id")).toString().trimmed();
        if (!tweetId.isEmpty()) {
            const QString msg = QStringLiteral("已成功发布到 X (tweet_id: %1)").arg(tweetId);
            recordResult(item, QStringLiteral("x"), QStringLiteral("publish"), draft, QStringLiteral("SUCCESS"), tweetId, QString());
            emit platformPublishFinished(requestId, QStringLiteral("x"), true, QStringLiteral("SUCCESS"), msg, tweetId);
        } else {
            QString detail = obj.value(QStringLiteral("detail")).toString();
            if (detail.isEmpty()) detail = obj.value(QStringLiteral("title")).toString();
            if (detail.isEmpty()) detail = QString::fromUtf8(body.left(180));
            const QString msg = QStringLiteral("X 接口返回异常 (HTTP %1): %2").arg(httpStatus).arg(detail.isEmpty() ? errStr : detail);
            recordResult(item, QStringLiteral("x"), mode, draft, QStringLiteral("FAILED"), QString(), msg);
            emit platformPublishFinished(requestId, QStringLiteral("x"), false, QStringLiteral("FAILED"), msg, QString());
        }
    });
}

QString PublishService::resolveRpaScriptPath() {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath(QStringLiteral("scripts/publish_rpa.py")),
        QDir(appDir).filePath(QStringLiteral("../../scripts/publish_rpa.py")),
        QDir::current().filePath(QStringLiteral("scripts/publish_rpa.py"))
    };
    for (const QString &p : candidates) {
        const QFileInfo fi(p);
        if (fi.exists() && fi.isFile()) {
            return fi.canonicalFilePath();
        }
    }
    return QString();
}

void PublishService::publishViaRpaOrAssist(const QString &requestId,
                                           const QString &platform,
                                           const QVariantMap &item,
                                           const QVariantMap &draft,
                                           const QString &mode)
{
    QString coverPath;
    QString cardsDir;
    const QStringList cardImages = renderVisualCards(item, draft, coverPath, &cardsDir);
    emit cardsGenerated(requestId, cardImages, coverPath, cardsDir);

    const QVariantMap cfg = AgentService::instance().getPublishConfig(platform);
    const QString dispatchMode = cfg.value(QStringLiteral("dispatchMode"), QStringLiteral("assist")).toString().trimmed().toLower();
    const QString defaultCreatorUrl = (platform == QStringLiteral("douyin"))
                                          ? QStringLiteral("https://creator.douyin.com/creator-micro/content/upload?default-tab=3")
                                          : QStringLiteral("https://mp.toutiao.com/profile_v4/graphic/publish");
    const QString creatorUrl = cfg.value(QStringLiteral("creatorUrl"), defaultCreatorUrl).toString().trimmed();

    const QString title = draft.value(QStringLiteral("title")).toString().trimmed();
    const QString desc = draft.value(QStringLiteral("desc")).toString().trimmed();
    const QString body = draft.value(QStringLiteral("body")).toString().trimmed();
    const QString tags = draft.value(QStringLiteral("tags")).toString().trimmed();

    const QString rpaScript = resolveRpaScriptPath();
    if (dispatchMode != QStringLiteral("rpa") || rpaScript.isEmpty()) {
        // 零外部依赖一键半自动模式：生成配图卡片 + 复制完整标题与描述文案 + 打开卡片目录与创作后台
        QString clipText;
        if (platform == QStringLiteral("douyin")) {
            clipText = QStringLiteral("%1\n\n%2").arg(title, desc);
        } else {
            clipText = QStringLiteral("%1\n\n【导语/描述】%2\n\n%3").arg(title, desc, body);
        }
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            cb->setText(clipText);
        }
        if (!cardsDir.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(cardsDir));
        }
        if (!creatorUrl.isEmpty()) {
            QDesktopServices::openUrl(QUrl(creatorUrl));
        }
        const QString msg = QStringLiteral("已生成配图卡片并复制%1标题与描述文案到剪贴板，已打开创作页与卡片目录。")
                                .arg(platform == QStringLiteral("douyin") ? QStringLiteral("抖音") : QStringLiteral("今日头条"));
        recordResult(item, platform, QStringLiteral("assist"), draft, QStringLiteral("ASSISTED"), cardsDir, QString());
        emit platformPublishFinished(requestId, platform, true, QStringLiteral("ASSISTED"), msg, cardsDir);
        return;
    }

    // Playwright RPA 全自动模式
    const QString payloadPath = QDir(cardsDir).filePath(QStringLiteral("publish_payload.json"));
    const QString profileDir = QDir(AppSettings::instance().resolvedDatabaseDir())
                                   .filePath(QStringLiteral("rpa_profiles/%1").arg(platform));
    QDir().mkpath(profileDir);

    QJsonObject payloadObj;
    payloadObj.insert(QStringLiteral("platform"), platform);
    payloadObj.insert(QStringLiteral("mode"), mode.isEmpty() ? QStringLiteral("draft") : mode);
    payloadObj.insert(QStringLiteral("title"), title);
    payloadObj.insert(QStringLiteral("desc"), desc);
    payloadObj.insert(QStringLiteral("body"), body);
    payloadObj.insert(QStringLiteral("tags"), tags);
    payloadObj.insert(QStringLiteral("creator_url"), creatorUrl);
    payloadObj.insert(QStringLiteral("profile_dir"), profileDir);
    payloadObj.insert(QStringLiteral("headless"), cfg.value(QStringLiteral("headless"), false).toBool());

    QJsonArray imgArr;
    for (const QString &imgPath : cardImages) {
        imgArr.append(imgPath);
    }
    payloadObj.insert(QStringLiteral("images"), imgArr);
    payloadObj.insert(QStringLiteral("cover"), coverPath);

    QFile pf(payloadPath);
    if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        pf.write(QJsonDocument(payloadObj).toJson(QJsonDocument::Indented));
        pf.close();
    }

    QString pythonExe = cfg.value(QStringLiteral("pythonPath")).toString().trimmed();
    if (pythonExe.isEmpty()) pythonExe = QStringLiteral("python");

    auto *proc = new QProcess(this);
    auto *timer = new QTimer(proc);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) proc->kill();
    });

    connect(proc, &QProcess::finished, this, [this, proc, timer, requestId, platform, item, draft, mode](int exitCode, QProcess::ExitStatus exitStatus) {
        timer->stop();
        const QString stdoutStr = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
        const QString stderrStr = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();

        const QJsonDocument doc = QJsonDocument::fromJson(stdoutStr.toUtf8());
        const QJsonObject obj = doc.object();
        const bool ok = (exitStatus == QProcess::NormalExit && exitCode == 0 && obj.value(QStringLiteral("ok")).toBool());
        const QString status = ok ? obj.value(QStringLiteral("status")).toString(QStringLiteral("DRAFT")) : QStringLiteral("FAILED");
        const QString msg = obj.value(QStringLiteral("message")).toString().isEmpty()
                                ? (stdoutStr.isEmpty() ? stderrStr : stdoutStr)
                                : obj.value(QStringLiteral("message")).toString();
        const QString extId = obj.value(QStringLiteral("external_id")).toString();

        recordResult(item, platform, mode, draft, status, extId, ok ? QString() : msg);
        emit platformPublishFinished(requestId, platform, ok, status, msg, extId);
    });

    connect(proc, &QProcess::errorOccurred, this, [this, proc, timer, requestId, platform, item, draft, mode](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            timer->stop();
            const QString msg = QStringLiteral("无法启动 Python RPA 进程: %1").arg(proc->errorString());
            proc->deleteLater();
            recordResult(item, platform, mode, draft, QStringLiteral("FAILED"), QString(), msg);
            emit platformPublishFinished(requestId, platform, false, QStringLiteral("FAILED"), msg, QString());
        }
    });

    timer->start(120000);
    proc->start(pythonExe, {rpaScript, QStringLiteral("--payload"), payloadPath});
}

void PublishService::recordResult(const QVariantMap &item,
                                  const QString &platform,
                                  const QString &mode,
                                  const QVariantMap &draft,
                                  const QString &status,
                                  const QString &externalId,
                                  const QString &errorMsg)
{
    QVariantMap rec;
    rec[QStringLiteral("sourceType")] = item.value(QStringLiteral("sourceType")).toString();
    rec[QStringLiteral("sourceId")] = item.value(QStringLiteral("sourceId")).toString();
    rec[QStringLiteral("platform")] = platform;
    rec[QStringLiteral("publishMode")] = mode;
    rec[QStringLiteral("generatedTitle")] = draft.value(QStringLiteral("title")).toString();
    rec[QStringLiteral("generatedDesc")] = draft.value(QStringLiteral("desc")).toString();
    rec[QStringLiteral("generatedBody")] = draft.value(QStringLiteral("body")).toString();
    rec[QStringLiteral("externalId")] = externalId;
    rec[QStringLiteral("status")] = status;
    rec[QStringLiteral("errorMsg")] = errorMsg;
    AgentService::instance().savePublishRecord(rec);
}
