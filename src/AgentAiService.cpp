#include "AgentAiService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QUrl>
#include <QUrlQuery>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkRequest>
#include <QVariantMap>
#include <QVector>

namespace {

struct ProviderSpec {
    QString id;
    QString name;
    QString displayName;
    QString placeholder;
    QString chatEndpoint;
    QString modelsEndpoint;
    QStringList defaultModels;
};

const QVector<ProviderSpec>& providerSpecs() {
    static const QVector<ProviderSpec> specs = {
        {
            QStringLiteral("deepseek"),
            QStringLiteral("DeepSeek (深度求索)"),
            QStringLiteral("DeepSeek大模型"),
            QStringLiteral("sk-..."),
            QStringLiteral("https://api.deepseek.com/chat/completions"),
            QStringLiteral("https://api.deepseek.com/models"),
            {QStringLiteral("deepseek-chat"), QStringLiteral("deepseek-reasoner")}
        },
        {
            QStringLiteral("glm"),
            QStringLiteral("智谱 GLM (BigModel)"),
            QStringLiteral("GLM大模型"),
            QStringLiteral("api_key.id"),
            QStringLiteral("https://open.bigmodel.cn/api/paas/v4/chat/completions"),
            QStringLiteral("https://open.bigmodel.cn/api/paas/v4/models"),
            {QStringLiteral("glm-4-plus"), QStringLiteral("glm-4-flash"), QStringLiteral("glm-4-long"), QStringLiteral("glm-4v-plus"), QStringLiteral("glm-3-turbo")}
        },
        {
            QStringLiteral("qwen"),
            QStringLiteral("通义千问 (Qwen/百炼)"),
            QStringLiteral("通义千问大模型"),
            QStringLiteral("sk-..."),
            QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions"),
            QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1/models"),
            {QStringLiteral("qwen-max"), QStringLiteral("qwen-plus"), QStringLiteral("qwen-turbo"), QStringLiteral("qwen-long")}
        },
        {
            QStringLiteral("moonshot"),
            QStringLiteral("月之暗面 (Moonshot Kimi)"),
            QStringLiteral("Kimi大模型"),
            QStringLiteral("sk-..."),
            QStringLiteral("https://api.moonshot.cn/v1/chat/completions"),
            QStringLiteral("https://api.moonshot.cn/v1/models"),
            {QStringLiteral("moonshot-v1-8k"), QStringLiteral("moonshot-v1-32k"), QStringLiteral("moonshot-v1-128k"), QStringLiteral("kimi-k2.5")}
        },
        {
            QStringLiteral("nvidia"),
            QStringLiteral("NVIDIA NIM (Kimi 3 等)"),
            QStringLiteral("NVIDIA大模型"),
            QStringLiteral("nvapi-..."),
            QStringLiteral("https://integrate.api.nvidia.com/v1/chat/completions"),
            QStringLiteral("https://integrate.api.nvidia.com/v1/models"),
            {QStringLiteral("moonshotai/kimi-k3.1-pro"), QStringLiteral("moonshotai/kimi-k2.5"), QStringLiteral("deepseek-ai/deepseek-r1"), QStringLiteral("qwen/qwen3-235b-a22b")}
        },
        {
            QStringLiteral("xai"),
            QStringLiteral("xAI (Grok)"),
            QStringLiteral("Grok大模型"),
            QStringLiteral("xai-..."),
            QStringLiteral("https://api.x.ai/v1/chat/completions"),
            QStringLiteral("https://api.x.ai/v1/models"),
            {QStringLiteral("grok-2-latest"), QStringLiteral("grok-2"), QStringLiteral("grok-beta"), QStringLiteral("grok-vision-beta")}
        },
        {
            QStringLiteral("gemini"),
            QStringLiteral("Google Gemini"),
            QStringLiteral("Gemini大模型"),
            QStringLiteral("AIzaSy..."),
            QStringLiteral("https://generativelanguage.googleapis.com"),
            QStringLiteral("https://generativelanguage.googleapis.com"),
            {QStringLiteral("gemini-2.5-flash"), QStringLiteral("gemini-flash-latest"), QStringLiteral("gemini-2.5-flash-lite"), QStringLiteral("gemini-2.0-flash"), QStringLiteral("gemini-pro-latest")}
        },
        {
            QStringLiteral("openai"),
            QStringLiteral("OpenAI (ChatGPT)"),
            QStringLiteral("OpenAI大模型"),
            QStringLiteral("sk-..."),
            QStringLiteral("https://api.openai.com/v1/chat/completions"),
            QStringLiteral("https://api.openai.com/v1/models"),
            {QStringLiteral("gpt-4o"), QStringLiteral("gpt-4o-mini"), QStringLiteral("o1"), QStringLiteral("o1-mini"), QStringLiteral("gpt-4-turbo")}
        },
        {
            QStringLiteral("custom"),
            QStringLiteral("自定义 (OpenAI 兼容端点)"),
            QStringLiteral("兼容端点大模型"),
            QStringLiteral("sk-... / nvapi-..."),
            QString(),
            QString(),
            {QStringLiteral("moonshotai/kimi-k3.1-pro"), QStringLiteral("deepseek-chat"), QStringLiteral("glm-4-flash"), QStringLiteral("gpt-4o-mini")}
        }
    };
    return specs;
}

const ProviderSpec* findProviderSpec(const QString &normalizedId) {
    for (const auto &spec : providerSpecs()) {
        if (spec.id == normalizedId) {
            return &spec;
        }
    }
    return nullptr;
}

QUrl normalizeOpenAiCompatibleUrl(const QString &rawEndpoint, bool forModels) {
    const QString trimmed = rawEndpoint.trimmed();
    if (trimmed.isEmpty()) {
        return QUrl();
    }
    QUrl url(trimmed);
    if (!url.isValid() || !url.scheme().startsWith(QStringLiteral("http"), Qt::CaseInsensitive) || url.host().isEmpty()) {
        return QUrl();
    }

    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }

    if (forModels) {
        if (path.endsWith(QStringLiteral("/models"), Qt::CaseInsensitive)) {
            // Keep as-is
        } else if (path.endsWith(QStringLiteral("/chat/completions"), Qt::CaseInsensitive)) {
            path.chop(17);
            path += QStringLiteral("/models");
        } else if (path.endsWith(QStringLiteral("/completions"), Qt::CaseInsensitive)) {
            path.chop(12);
            path += QStringLiteral("/models");
        } else if (path.isEmpty()) {
            path = QStringLiteral("/v1/models");
        } else {
            path += QStringLiteral("/models");
        }
    } else {
        if (path.endsWith(QStringLiteral("/chat/completions"), Qt::CaseInsensitive)
            || path.endsWith(QStringLiteral("/completions"), Qt::CaseInsensitive)) {
            // Keep as-is
        } else if (path.endsWith(QStringLiteral("/models"), Qt::CaseInsensitive)) {
            path.chop(7);
            path += QStringLiteral("/chat/completions");
        } else if (path.isEmpty()) {
            path = QStringLiteral("/v1/chat/completions");
        } else {
            path += QStringLiteral("/chat/completions");
        }
    }

    url.setPath(path);
    return url;
}

QString normalizeGeminiBaseOrigin(const QString &customEndpoint) {
    QString base = customEndpoint.trimmed();
    if (base.isEmpty()) {
        return QStringLiteral("https://generativelanguage.googleapis.com");
    }
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    const int v1Idx = base.indexOf(QStringLiteral("/v1beta"), 0, Qt::CaseInsensitive);
    if (v1Idx > 0) {
        base = base.left(v1Idx);
    }
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    return base;
}

} // namespace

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

QString AgentAiService::normalizeProvider(const QString &provider) {
    QString p = provider.trimmed().toLower();
    if (p == QStringLiteral("zhipu")) p = QStringLiteral("glm");
    if (p.isEmpty() || !findProviderSpec(p)) {
        return QStringLiteral("deepseek");
    }
    return p;
}

QVariantList AgentAiService::providerOptions() {
    QVariantList list;
    for (const auto &spec : providerSpecs()) {
        QVariantMap item;
        item.insert(QStringLiteral("id"), spec.id);
        item.insert(QStringLiteral("name"), spec.name);
        item.insert(QStringLiteral("displayName"), spec.displayName);
        item.insert(QStringLiteral("placeholder"), spec.placeholder);
        item.insert(QStringLiteral("defaultEndpoint"), spec.chatEndpoint);
        item.insert(QStringLiteral("defaultModels"), spec.defaultModels);
        list.append(item);
    }
    return list;
}

QString AgentAiService::providerDisplayName(const QString &provider) {
    const auto *spec = findProviderSpec(normalizeProvider(provider));
    return spec ? spec->displayName : QStringLiteral("大模型");
}

QString AgentAiService::providerPlaceholder(const QString &provider) {
    const auto *spec = findProviderSpec(normalizeProvider(provider));
    return spec ? spec->placeholder : QStringLiteral("sk-...");
}

QString AgentAiService::defaultProviderEndpoint(const QString &provider) {
    const auto *spec = findProviderSpec(normalizeProvider(provider));
    return spec ? spec->chatEndpoint : QString();
}

QStringList AgentAiService::defaultModelsForProvider(const QString &provider) {
    const auto *spec = findProviderSpec(normalizeProvider(provider));
    return spec ? spec->defaultModels : QStringList{QStringLiteral("deepseek-chat")};
}

QString AgentAiService::defaultProvider() const {
    return normalizeProvider(AppSettings::instance().llmProvider());
}

QString AgentAiService::defaultApiKey() const {
    return AppSettings::instance().xaiApiKey().trimmed();
}

QString AgentAiService::defaultCustomEndpoint() const {
    return AppSettings::instance().llmCustomEndpoint().trimmed();
}

QString AgentAiService::resolveModelForProvider(const QString &provider, const QString &requestedModel) {
    const QString p = normalizeProvider(provider);
    const QString m = requestedModel.trimmed();
    const QStringList defaults = defaultModelsForProvider(p);
    const QString fallback = defaults.isEmpty() ? QStringLiteral("deepseek-chat") : defaults.first();

    if (m.isEmpty()) {
        return fallback;
    }

    if (p == QStringLiteral("gemini")) {
        if (!m.contains(QStringLiteral("gemini"), Qt::CaseInsensitive)) {
            return QStringLiteral("gemini-2.5-flash");
        }
        return m;
    } else if (p == QStringLiteral("xai")) {
        if (!m.contains(QStringLiteral("grok"), Qt::CaseInsensitive)) {
            return QStringLiteral("grok-2-latest");
        }
        return m;
    } else if (p == QStringLiteral("deepseek")) {
        if (!m.contains(QStringLiteral("deepseek"), Qt::CaseInsensitive)) {
            return QStringLiteral("deepseek-chat");
        }
        return m;
    } else if (p == QStringLiteral("glm")) {
        if (!m.contains(QStringLiteral("glm"), Qt::CaseInsensitive)) {
            return QStringLiteral("glm-4-flash");
        }
        return m;
    } else if (p == QStringLiteral("qwen")) {
        if (!m.contains(QStringLiteral("qwen"), Qt::CaseInsensitive)) {
            return QStringLiteral("qwen-plus");
        }
        return m;
    } else if (p == QStringLiteral("moonshot")) {
        if (!m.contains(QStringLiteral("moonshot"), Qt::CaseInsensitive)
            && !m.contains(QStringLiteral("kimi"), Qt::CaseInsensitive)) {
            return QStringLiteral("moonshot-v1-8k");
        }
        return m;
    } else if (p == QStringLiteral("openai")) {
        if (!m.contains(QStringLiteral("gpt"), Qt::CaseInsensitive)
            && !m.contains(QStringLiteral("o1"), Qt::CaseInsensitive)
            && !m.contains(QStringLiteral("o3"), Qt::CaseInsensitive)
            && !m.contains(QStringLiteral("o4"), Qt::CaseInsensitive)) {
            return QStringLiteral("gpt-4o-mini");
        }
        return m;
    }

    // nvidia / custom allow arbitrary model identifiers such as moonshotai/kimi-k3.1-pro
    return m;
}

QString AgentAiService::defaultModel() const {
    return resolveModelForProvider(defaultProvider(), AppSettings::instance().xaiModel());
}

QUrl AgentAiService::resolveEndpointUrl(const QString &provider, const QString &model, const QString &apiKey, const QString &customEndpoint) {
    const QString prov = normalizeProvider(provider);

    if (prov == QStringLiteral("gemini")) {
        QString geminiModel = model.trimmed();
        if (geminiModel.startsWith(QStringLiteral("models/"))) {
            geminiModel = geminiModel.mid(7);
        }
        const QString base = normalizeGeminiBaseOrigin(customEndpoint);
        const QUrl baseUrl(base);
        if (!baseUrl.isValid() || !baseUrl.scheme().startsWith(QStringLiteral("http"), Qt::CaseInsensitive)) {
            return QUrl();
        }
        return QUrl(QStringLiteral("%1/v1beta/models/%2:generateContent?key=%3")
                        .arg(base, geminiModel, QString::fromUtf8(QUrl::toPercentEncoding(apiKey.trimmed()))));
    }

    if (!customEndpoint.trimmed().isEmpty()) {
        return normalizeOpenAiCompatibleUrl(customEndpoint, false);
    }

    const auto *spec = findProviderSpec(prov);
    return (spec && !spec->chatEndpoint.isEmpty()) ? QUrl(spec->chatEndpoint) : QUrl();
}

QUrl AgentAiService::resolveModelsEndpointUrl(const QString &provider, const QString &apiKey, const QString &customEndpoint) {
    const QString prov = normalizeProvider(provider);

    if (prov == QStringLiteral("gemini")) {
        const QString base = normalizeGeminiBaseOrigin(customEndpoint);
        const QUrl baseUrl(base);
        if (!baseUrl.isValid() || !baseUrl.scheme().startsWith(QStringLiteral("http"), Qt::CaseInsensitive)) {
            return QUrl();
        }
        return QUrl(QStringLiteral("%1/v1beta/models?key=%2&pageSize=100")
                        .arg(base, QString::fromUtf8(QUrl::toPercentEncoding(apiKey.trimmed()))));
    }

    if (!customEndpoint.trimmed().isEmpty()) {
        return normalizeOpenAiCompatibleUrl(customEndpoint, true);
    }

    const auto *spec = findProviderSpec(prov);
    return (spec && !spec->modelsEndpoint.isEmpty()) ? QUrl(spec->modelsEndpoint) : QUrl();
}

bool AgentAiService::parseModelListResponse(const QString &provider, const QByteArray &data, QStringList &outModels, QString &outError) {
    outModels.clear();
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &pe);
    if (pe.error != QJsonParseError::NoError) {
        outError = QStringLiteral("解析模型数据失败 (JSON 无效)");
        return false;
    }

    const QString prov = normalizeProvider(provider);
    if (prov == QStringLiteral("gemini")) {
        const QJsonArray arr = doc.object().value(QStringLiteral("models")).toArray();
        for (const QJsonValue &v : arr) {
            const QJsonObject o = v.toObject();
            const QJsonArray methods = o.value(QStringLiteral("supportedGenerationMethods")).toArray();
            bool canGen = false;
            for (const QJsonValue &m : methods) {
                if (m.toString() == QStringLiteral("generateContent")) {
                    canGen = true;
                    break;
                }
            }
            if (!canGen) continue;
            QString name = o.value(QStringLiteral("name")).toString();
            if (name.startsWith(QStringLiteral("models/"))) name = name.mid(7);
            if (!name.isEmpty()) outModels.append(name);
        }
    } else {
        QJsonArray arr = doc.object().value(QStringLiteral("data")).toArray();
        if (arr.isEmpty() && doc.isArray()) arr = doc.array();
        for (const QJsonValue &v : arr) {
            const QString id = v.toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty()) outModels.append(id);
        }
    }

    outModels.removeDuplicates();
    outModels.sort();
    return true;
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

void AgentAiService::resolveCallConfig(const QString &provider,
                                       const QString &model,
                                       const QString &apiKey,
                                       const QString &customEndpoint,
                                       QString &outProv,
                                       QString &outModel,
                                       QString &outKey,
                                       QString &outEndpoint) const
{
    const bool useDefaultProv = provider.trimmed().isEmpty();
    outProv = useDefaultProv ? defaultProvider() : normalizeProvider(provider);

    outKey = apiKey.trimmed();
    if (outKey.isEmpty()) {
        outKey = defaultApiKey();
    }

    const QString requestedModel = model.trimmed().isEmpty() ? defaultModel() : model.trimmed();
    outModel = resolveModelForProvider(outProv, requestedModel);

    outEndpoint = customEndpoint.trimmed();
    if (outEndpoint.isEmpty() && useDefaultProv) {
        outEndpoint = defaultCustomEndpoint();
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

    QString prov, mdl, key, endpoint;
    resolveCallConfig(provider, model, apiKey, customEndpoint, prov, mdl, key, endpoint);

    if (key.isEmpty()) {
        emit answerFailed(q, QStringLiteral("未检测到 API Key。请在下方输入或在「设置中心 - AI 价格预测与模型」中配置 API Key。"));
        return;
    }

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
        systemPrompt, userContent, prov, mdl, key, endpoint, 60000,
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

    QString prov, mdl, key, endpoint;
    resolveCallConfig(provider, model, apiKey, customEndpoint, prov, mdl, key, endpoint);

    if (key.isEmpty()) {
        callback(false, QStringLiteral("未配置 AI API Key。请在「设置中心 - AI 模型配置」中填写 API Key。"), prov, mdl);
        return;
    }

    QPointer<QObject> guard(receiver);
    dispatchCompletionRequest(
        systemPrompt, userPrompt, prov, mdl, key, endpoint, timeoutMs,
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
    const QUrl url = resolveEndpointUrl(prov, mdl, key, customEndpoint);
    if (!url.isValid() || url.isEmpty()) {
        if (callback) {
            callback(false, QStringLiteral("未配置有效接口端点 URL。请在设置中填写 OpenAI 兼容端点（如 https://integrate.api.nvidia.com/v1/chat/completions）。"), prov, mdl);
        }
        return nullptr;
    }

    const int boundedTimeoutMs = qBound(5000, timeoutMs, 120000);
    QNetworkRequest request;
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/1.4.0 (AI Agent Module)"));
    request.setTransferTimeout(boundedTimeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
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
        body.insert(QStringLiteral("max_tokens"), mdl.contains(QStringLiteral("-8k"), Qt::CaseInsensitive) ? 2048 : 4096);

        QJsonArray messages;
        if (!systemPrompt.trimmed().isEmpty()) {
            messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), systemPrompt}});
        }
        messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), userContent}});
        body.insert(QStringLiteral("messages"), messages);
        payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
        Logger::info(QStringLiteral("AgentAiService: sending request to %1 (%2) model=%3").arg(prov, url.toString(), mdl));
    }

    auto timer = std::make_shared<QElapsedTimer>();
    timer->start();

    QNetworkReply *reply = m_nam->post(request, payload);
    if (!reply) {
        if (callback) {
            callback(false, QStringLiteral("创建网络请求失败"), prov, mdl);
        }
        return nullptr;
    }

    connect(reply, &QNetworkReply::finished, this, [this, reply, timer, boundedTimeoutMs, prov, mdl, callback]() {
        if (m_currentReply == reply) {
            m_currentReply.clear();
        }

        const qint64 elapsedMs = timer->elapsed();
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray responseData = reply->isOpen() ? reply->readAll() : QByteArray();
        reply->deleteLater();

        if (err != QNetworkReply::NoError) {
            const QString hint = formatNetworkErrorMessage(prov, mdl, err, errStr, statusCode, elapsedMs, boundedTimeoutMs, responseData);
            Logger::error(QStringLiteral("AgentAiService network error: %1 (HTTP %2, elapsed=%3ms)").arg(errStr, QString::number(statusCode), QString::number(elapsedMs)));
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

QString AgentAiService::extractApiErrorMessage(const QByteArray &data) {
    if (data.trimmed().isEmpty()) {
        return QString();
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(data, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        return QString();
    }
    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error"))) {
        const QJsonValue ev = root.value(QStringLiteral("error"));
        if (ev.isObject()) {
            const QString m = ev.toObject().value(QStringLiteral("message")).toString().trimmed();
            if (!m.isEmpty()) return m;
        } else if (ev.isString()) {
            const QString m = ev.toString().trimmed();
            if (!m.isEmpty()) return m;
        }
    }
    for (const char *key : {"message", "detail", "msg"}) {
        const QString m = root.value(QLatin1String(key)).toString().trimmed();
        if (!m.isEmpty()) return m;
    }
    return QString();
}

QString AgentAiService::formatNetworkErrorMessage(const QString &provider,
                                                  const QString &model,
                                                  QNetworkReply::NetworkError err,
                                                  const QString &errStr,
                                                  int statusCode,
                                                  qint64 elapsedMs,
                                                  int timeoutMs,
                                                  const QByteArray &responseData)
{
    const QString apiErrMsg = extractApiErrorMessage(responseData);
    const bool isTimeout = (err == QNetworkReply::TimeoutError)
                           || (err == QNetworkReply::OperationCanceledError && timeoutMs > 0 && elapsedMs >= timeoutMs - 500);

    if (err == QNetworkReply::ProxyConnectionRefusedError || errStr.contains(QStringLiteral("Proxy"), Qt::CaseInsensitive)) {
        return QStringLiteral("无法连接本地代理 (%1:%2)！请检查代理客户端是否已开启，或在「网络代理」设置中关闭代理或修改端口。")
            .arg(AppSettings::instance().proxyHost(), QString::number(AppSettings::instance().proxyPort()));
    }
    if (isTimeout) {
        return QStringLiteral("请求超时 (%1s)！服务商响应过慢或当前模型拥堵（若使用海外模型请检查代理配置，或更换响应更快的模型）。")
            .arg(QString::number(qMax(1, timeoutMs / 1000)));
    }
    if (err == QNetworkReply::OperationCanceledError) {
        return QStringLiteral("请求已取消");
    }
    if (statusCode == 401) {
        return QStringLiteral("鉴权失败 (HTTP 401)！API Key 无效或未激活，请核对 Key 与服务商是否匹配。");
    }
    if (statusCode == 404) {
        return QStringLiteral("接口或模型不存在 (HTTP 404)！请检查兼容端点 URL 与模型名 [%1]。").arg(model);
    }
    if (statusCode == 429) {
        return QStringLiteral("调用超限或额度耗尽 (HTTP 429)！配额已用尽或请求过于频繁，请稍后再试。");
    }
    if (statusCode == 529 || statusCode >= 500) {
        return QStringLiteral("服务商繁忙或过载 (HTTP %1)%2")
            .arg(QString::number(statusCode), apiErrMsg.isEmpty() ? QString() : QStringLiteral(": ") + apiErrMsg);
    }
    if (err == QNetworkReply::HostNotFoundError) {
        return QStringLiteral("无法解析服务器域名！请检查端点 URL、网络连接及 DNS 配置。");
    }
    if (!apiErrMsg.isEmpty()) {
        return QStringLiteral("%1 接口报错 (HTTP %2): %3").arg(provider.toUpper(), QString::number(statusCode), apiErrMsg);
    }
    return QStringLiteral("连接失败: %1 (HTTP %2)").arg(errStr, QString::number(statusCode));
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
            const QJsonObject pObj = p.toObject();
            if (pObj.value(QStringLiteral("thought")).toBool()) {
                continue;
            }
            const QString tx = pObj.value(QStringLiteral("text")).toString();
            if (!tx.isEmpty()) {
                if (!answer.isEmpty()) answer += QLatin1Char('\n');
                answer += tx;
            }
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
    const QString errMsg = extractApiErrorMessage(data);
    if (!errMsg.isEmpty()) {
        outError = QStringLiteral("%1 接口报错: %2").arg(provider.toUpper(), errMsg);
        return false;
    }

    QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    if (!choices.isEmpty()) {
        QJsonObject first = choices.at(0).toObject();
        QJsonObject message = first.value(QStringLiteral("message")).toObject();
        const QJsonValue contentVal = message.value(QStringLiteral("content"));
        QString answer;
        if (contentVal.isString()) {
            answer = contentVal.toString();
        } else if (contentVal.isArray()) {
            for (const auto &part : contentVal.toArray()) {
                const QJsonObject po = part.toObject();
                const QString tx = po.value(QStringLiteral("text")).toString();
                if (!tx.isEmpty()) {
                    answer += tx;
                }
            }
        }
        if (!answer.trimmed().isEmpty()) {
            outText = answer.trimmed();
            return true;
        }
        if (!message.value(QStringLiteral("reasoning_content")).toString().trimmed().isEmpty()) {
            outError = QStringLiteral("%1 模型仅输出推理内容未输出正文 (可检查 max_tokens)").arg(provider.toUpper());
            return false;
        }
    }

    outError = QStringLiteral("未能获取 %1 模型有效回复内容").arg(provider.toUpper());
    return false;
}
