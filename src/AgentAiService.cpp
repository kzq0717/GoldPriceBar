#include "AgentAiService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QUrl>
#include <QUrlQuery>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkRequest>

AgentAiService& AgentAiService::instance() {
    static AgentAiService inst;
    return inst;
}

AgentAiService::AgentAiService(QObject *parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
{
}

AgentAiService::~AgentAiService() {
    cancel();
}

bool AgentAiService::isBusy() const {
    return (m_currentReply != nullptr && m_currentReply->isRunning());
}

QString AgentAiService::defaultProvider() const {
    QString p = AppSettings::instance().llmProvider().trimmed().toLower();
    if (p == QStringLiteral("zhipu")) p = QStringLiteral("glm");
    return p.isEmpty() ? QStringLiteral("gemini") : p;
}

QString AgentAiService::defaultApiKey() const {
    return AppSettings::instance().xaiApiKey().trimmed();
}

QString AgentAiService::resolveModelForProvider(const QString &provider, const QString &requestedModel) {
    QString p = provider.trimmed().toLower();
    if (p == QStringLiteral("zhipu")) p = QStringLiteral("glm");
    const QString m = requestedModel.trimmed();

    if (p == QStringLiteral("gemini")) {
        if (m.isEmpty() || !m.contains(QStringLiteral("gemini"), Qt::CaseInsensitive)) {
            return QStringLiteral("gemini-2.5-flash");
        }
        return m;
    } else if (p == QStringLiteral("xai")) {
        if (m.isEmpty() || (!m.contains(QStringLiteral("grok"), Qt::CaseInsensitive))) {
            return QStringLiteral("grok-2-latest");
        }
        return m;
    } else if (p == QStringLiteral("deepseek")) {
        if (m.isEmpty() || !m.contains(QStringLiteral("deepseek"), Qt::CaseInsensitive)) {
            return QStringLiteral("deepseek-chat");
        }
        return m;
    } else if (p == QStringLiteral("glm")) {
        if (m.isEmpty() || !m.contains(QStringLiteral("glm"), Qt::CaseInsensitive)) {
            return QStringLiteral("glm-4-flash");
        }
        return m;
    } else if (p == QStringLiteral("qwen")) {
        if (m.isEmpty() || !m.contains(QStringLiteral("qwen"), Qt::CaseInsensitive)) {
            return QStringLiteral("qwen-plus");
        }
        return m;
    } else if (p == QStringLiteral("moonshot")) {
        if (m.isEmpty() || !m.contains(QStringLiteral("moonshot"), Qt::CaseInsensitive)) {
            return QStringLiteral("moonshot-v1-8k");
        }
        return m;
    } else if (p == QStringLiteral("openai")) {
        if (m.isEmpty() || (!m.contains(QStringLiteral("gpt"), Qt::CaseInsensitive) && !m.contains(QStringLiteral("o1"), Qt::CaseInsensitive))) {
            return QStringLiteral("gpt-4o-mini");
        }
        return m;
    }
    return m.isEmpty() ? QStringLiteral("deepseek-chat") : m;
}

QString AgentAiService::defaultModel() const {
    return resolveModelForProvider(defaultProvider(), AppSettings::instance().xaiModel());
}

QUrl AgentAiService::resolveEndpointUrl(const QString &provider, const QString &model, const QString &apiKey, const QString &customEndpoint) {
    QString prov = provider.trimmed().toLower();
    if (prov == QStringLiteral("zhipu")) prov = QStringLiteral("glm");

    if (prov == QStringLiteral("gemini")) {
        QString geminiModel = model.trimmed();
        if (geminiModel.startsWith(QStringLiteral("models/"))) {
            geminiModel = geminiModel.mid(7);
        }
        return QUrl(QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/%1:generateContent?key=%2")
                        .arg(geminiModel, QString::fromUtf8(QUrl::toPercentEncoding(apiKey.trimmed()))));
    }

    if (!customEndpoint.trimmed().isEmpty()) {
        return QUrl(customEndpoint.trimmed());
    }
    if (prov == QStringLiteral("xai")) return QUrl(QStringLiteral("https://api.x.ai/v1/chat/completions"));
    if (prov == QStringLiteral("deepseek")) return QUrl(QStringLiteral("https://api.deepseek.com/chat/completions"));
    if (prov == QStringLiteral("glm")) return QUrl(QStringLiteral("https://open.bigmodel.cn/api/paas/v4/chat/completions"));
    if (prov == QStringLiteral("qwen")) return QUrl(QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"));
    if (prov == QStringLiteral("moonshot")) return QUrl(QStringLiteral("https://api.moonshot.cn/v1/chat/completions"));
    return QUrl(QStringLiteral("https://api.openai.com/v1/chat/completions"));
}

QString AgentAiService::selectSystemPromptForContext(const QString &contextTopic, const QString &question) {
    const QString combined = (contextTopic + QLatin1Char(' ') + question).toLower();
    if (combined.contains(QStringLiteral("rust")) || combined.contains(QStringLiteral("cargo")) || combined.contains(QStringLiteral("borrow"))) {
        return QStringLiteral(
            "你是一位精通 Rust 系统编程、所有权与生命周期模型、Tokio 异步并发及高性能工程架构的资深专家兼导师。\n"
            "请遵循以下回答准则：\n"
            "1. 结论先行，直击所有权、借用检查、内存布局与零成本抽象底层原理；\n"
            "2. 提供高质量、可编译的惯用 Rust 代码范例，附带关键注释；\n"
            "3. 明确指出常见编译报错陷阱、并发安全要点与工程最佳实践；\n"
            "4. 输出使用清晰的 Markdown 格式，代码块注明 rust 语法高亮。"
        );
    }
    if (combined.contains(QStringLiteral("github")) || combined.contains(QStringLiteral("开源")) || combined.contains(QStringLiteral("【任务】"))) {
        return QStringLiteral(
            "你是一位资深软件架构师兼开源技术顾问。\n"
            "请围绕用户的任务目标或开源项目主题，给出准确、结构化、可落地的技术分析、架构拆解与工程建议，使用清晰的 Markdown 格式输出。"
        );
    }
    return QStringLiteral(
        "你是一位精通现代 C++ (C++11/14/17/20/23)、系统底层机理、高性能并发编程与软件架构的资深专家兼耐心导师。\n"
        "你的任务是为学员解答 C++ 与计算机底层核心疑难，针对学员所学主题进行深度延伸与面试重点剖析。\n"
        "请遵循以下回答准则：\n"
        "1. 结论先行，直击底层运行本质（如内存布局、对象生命周期、编译器行为或汇编细节）；\n"
        "2. 提供高质量、可编译的现代 C++ 精辟代码范例，附带关键行注释；\n"
        "3. 明确指出生产环境中的常见踩坑点、未定义行为 (UB) 或大厂面试高频追问方向；\n"
        "4. 输出排版使用清晰优雅的 Markdown 格式，代码块注明 cpp 语法高亮。"
    );
}

void AgentAiService::cancel() {
    if (m_currentReply) {
        if (m_currentReply->isRunning()) {
            m_currentReply->abort();
        }
        m_currentReply->deleteLater();
        m_currentReply.clear();
    }
}

void AgentAiService::askQuestion(const QString &question,
                                 const QString &contextTopic,
                                 const QString &provider,
                                 const QString &model,
                                 const QString &apiKey,
                                 const QString &customEndpoint)
{
    cancel();

    const QString q = question.trimmed();
    if (q.isEmpty()) {
        emit answerFailed(QString(), QStringLiteral("提问内容不能为空"));
        return;
    }

    QString prov = provider.trimmed().toLower();
    if (prov == QStringLiteral("zhipu")) prov = QStringLiteral("glm");
    if (prov.isEmpty()) prov = defaultProvider();

    QString key = apiKey.trimmed();
    if (key.isEmpty()) key = defaultApiKey();

    if (key.isEmpty()) {
        emit answerFailed(q, QStringLiteral("未检测到 API Key。请在下方输入或在「系统设置 - AI研判」中配置 API Key。"));
        return;
    }

    const QString mdl = resolveModelForProvider(prov, model.trimmed().isEmpty() ? defaultModel() : model);

    m_activeQuestion = q;
    m_activeProvider = prov;
    m_activeModel = mdl;

    emit answerStarted(q);

    const QString systemPrompt = selectSystemPromptForContext(contextTopic, q);
    QString userContent;
    if (!contextTopic.trimmed().isEmpty()) {
        userContent = QStringLiteral("【当前所学课题/背景】\n%1\n\n【学员提问/延伸追问】\n%2")
                          .arg(contextTopic.trimmed(), q);
    } else {
        userContent = q;
    }

    m_currentReply = dispatchCompletionRequest(
        systemPrompt, userContent, prov, mdl, key, customEndpoint, 45000,
        [this, q](bool ok, const QString &contentOrErr, const QString &usedProv, const QString &usedModel) {
            if (ok) {
                emit answerFinished(q, contentOrErr, usedProv, usedModel);
            } else {
                emit answerFailed(q, contentOrErr);
            }
        });
}

void AgentAiService::sendCompletion(const QString &systemPrompt,
                                    const QString &userPrompt,
                                    QObject *receiver,
                                    CompletionCallback callback,
                                    const QString &provider,
                                    const QString &model,
                                    const QString &apiKey,
                                    const QString &customEndpoint,
                                    int timeoutMs)
{
    if (!callback) return;

    QString prov = provider.trimmed().toLower();
    if (prov == QStringLiteral("zhipu")) prov = QStringLiteral("glm");
    if (prov.isEmpty()) prov = defaultProvider();

    QString key = apiKey.trimmed();
    if (key.isEmpty()) key = defaultApiKey();

    const QString mdl = resolveModelForProvider(prov, model.trimmed().isEmpty() ? defaultModel() : model);

    if (key.isEmpty()) {
        callback(false, QStringLiteral("未配置 AI API Key。请在「设置 - AI研判」中填写 API Key。"), prov, mdl);
        return;
    }

    QPointer<QObject> guard(receiver);
    dispatchCompletionRequest(
        systemPrompt, userPrompt, prov, mdl, key, customEndpoint, timeoutMs,
        [receiver, guard, callback](bool ok, const QString &contentOrErr, const QString &usedProv, const QString &usedModel) {
            if (receiver != nullptr && guard.isNull()) {
                return;
            }
            callback(ok, contentOrErr, usedProv, usedModel);
        });
}

QNetworkReply* AgentAiService::dispatchCompletionRequest(const QString &systemPrompt,
                                                         const QString &userContent,
                                                         const QString &prov,
                                                         const QString &mdl,
                                                         const QString &key,
                                                         const QString &customEndpoint,
                                                         int timeoutMs,
                                                         CompletionCallback callback)
{
    QNetworkRequest request;
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/1.4.0 (AI Agent Module)"));
    request.setTransferTimeout(qBound(5000, timeoutMs, 120000));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    const QUrl url = resolveEndpointUrl(prov, mdl, key, customEndpoint);
    request.setUrl(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));

    QByteArray payload;
    if (prov == QStringLiteral("gemini")) {
        QJsonObject body;
        QJsonArray contents;
        QJsonObject userMsg;
        userMsg.insert(QStringLiteral("role"), QStringLiteral("user"));
        QJsonArray parts;
        const QString merged = systemPrompt.trimmed().isEmpty()
                                   ? userContent
                                   : (systemPrompt + QStringLiteral("\n\n---\n\n") + userContent);
        parts.append(QJsonObject{{QStringLiteral("text"), merged}});
        userMsg.insert(QStringLiteral("parts"), parts);
        contents.append(userMsg);
        body.insert(QStringLiteral("contents"), contents);

        QJsonObject genCfg;
        genCfg.insert(QStringLiteral("maxOutputTokens"), 4096);
        genCfg.insert(QStringLiteral("temperature"), 0.4);
        body.insert(QStringLiteral("generationConfig"), genCfg);
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        Logger::info(QStringLiteral("AgentAiService: sending request to Gemini model=%1").arg(mdl));
    } else {
        request.setRawHeader("Authorization", QByteArray("Bearer ") + key.toUtf8());
        QJsonObject body;
        body.insert(QStringLiteral("model"), mdl);
        body.insert(QStringLiteral("temperature"), 0.4);
        body.insert(QStringLiteral("max_tokens"), 4096);

        QJsonArray messages;
        if (!systemPrompt.trimmed().isEmpty()) {
            messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), systemPrompt}});
        }
        messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), userContent}});
        body.insert(QStringLiteral("messages"), messages);
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        Logger::info(QStringLiteral("AgentAiService: sending request to %1 (%2) model=%3").arg(prov, url.toString(), mdl));
    }

    QNetworkReply *reply = m_nam->post(request, payload);
    if (!reply) {
        if (callback) {
            callback(false, QStringLiteral("创建网络请求失败"), prov, mdl);
        }
        return nullptr;
    }

    connect(reply, &QNetworkReply::finished, this, [this, reply, prov, mdl, callback]() {
        if (m_currentReply == reply) {
            m_currentReply.clear();
        }

        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseData = reply->readAll();
        reply->deleteLater();

        if (err == QNetworkReply::OperationCanceledError && responseData.isEmpty()) {
            if (callback) {
                callback(false, QStringLiteral("请求已取消或超时"), prov, mdl);
            }
            return;
        }

        if (err != QNetworkReply::NoError && responseData.isEmpty()) {
            QString hint;
            if (err == QNetworkReply::ProxyConnectionRefusedError || errStr.contains(QStringLiteral("Proxy"), Qt::CaseInsensitive)) {
                hint = QStringLiteral("无法连接本地代理服务 (127.0.0.1:%1)，请检查代理软件是否开启或在设置中关闭代理").arg(AppSettings::instance().proxyPort());
            } else {
                hint = QStringLiteral("网络请求失败: %1 (HTTP %2，若为海外模型请检查系统代理)").arg(errStr, QString::number(statusCode));
            }
            Logger::error(QStringLiteral("AgentAiService network error: %1 (HTTP %2)").arg(errStr, QString::number(statusCode)));
            if (callback) {
                callback(false, hint, prov, mdl);
            }
            return;
        }

        QString text;
        QString parseErr;
        const bool ok = (prov == QStringLiteral("gemini"))
                            ? parseGeminiResponseText(responseData, text, parseErr)
                            : parseOpenAiResponseText(prov, responseData, text, parseErr);
        if (ok) {
            Logger::info(QStringLiteral("AgentAiService: %1 answered successfully (%2 chars)").arg(prov, QString::number(text.length())));
            if (callback) callback(true, text, prov, mdl);
        } else {
            if (callback) callback(false, parseErr, prov, mdl);
        }
    });

    return reply;
}

bool AgentAiService::parseGeminiResponseText(const QByteArray &data, QString &outText, QString &outError) {
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        Logger::error(QStringLiteral("AgentAiService: Gemini invalid JSON response: %1").arg(QString::fromUtf8(data.left(200))));
        outError = QStringLiteral("模型响应格式解析失败: %1").arg(QString::fromUtf8(data.left(120)).trimmed());
        return false;
    }

    QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error"))) {
        QJsonObject errObj = root.value(QStringLiteral("error")).toObject();
        QString msg = errObj.value(QStringLiteral("message")).toString();
        outError = QStringLiteral("Gemini 接口报错: %1").arg(msg);
        return false;
    }

    QJsonArray candidates = root.value(QStringLiteral("candidates")).toArray();
    if (!candidates.isEmpty()) {
        QJsonObject first = candidates.at(0).toObject();
        QJsonObject content = first.value(QStringLiteral("content")).toObject();
        QJsonArray parts = content.value(QStringLiteral("parts")).toArray();
        QString answer;
        for (const auto &p : parts) {
            answer += p.toObject().value(QStringLiteral("text")).toString();
        }
        if (!answer.trimmed().isEmpty()) {
            outText = answer.trimmed();
            return true;
        }

        const QString finishReason = first.value(QStringLiteral("finishReason")).toString();
        if (!finishReason.isEmpty() && finishReason != QStringLiteral("STOP")) {
            outError = QStringLiteral("Gemini 终止输出 (原因: %1)").arg(finishReason);
            return false;
        }
    }

    outError = QStringLiteral("未能获取 Gemini 模型有效回复内容");
    return false;
}

bool AgentAiService::parseOpenAiResponseText(const QString &provider, const QByteArray &data, QString &outText, QString &outError) {
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        Logger::error(QStringLiteral("AgentAiService: OpenAI invalid JSON response: %1").arg(QString::fromUtf8(data.left(200))));
        outError = QStringLiteral("模型响应格式解析失败: %1").arg(QString::fromUtf8(data.left(120)).trimmed());
        return false;
    }

    QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error"))) {
        QJsonObject errObj = root.value(QStringLiteral("error")).toObject();
        QString msg = errObj.value(QStringLiteral("message")).toString();
        outError = QStringLiteral("%1 接口报错: %2").arg(provider.toUpper(), msg);
        return false;
    }

    QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (!choices.isEmpty()) {
        QJsonObject first = choices.at(0).toObject();
        QJsonObject message = first.value(QStringLiteral("message")).toObject();
        QString answer = message.value(QStringLiteral("content")).toString();
        if (!answer.trimmed().isEmpty()) {
            outText = answer.trimmed();
            return true;
        }
    }

    outError = QStringLiteral("未能获取 %1 模型有效回复内容").arg(provider.toUpper());
    return false;
}
