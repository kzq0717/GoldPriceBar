import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: modalRoot
    anchors.fill: parent
    color: "#B8000000"
    visible: false
    z: 99

    property string activeReqId: ""
    property var currentItem: ({})
    property string activePlatform: "wechat" // wechat | x | toutiao | douyin
    property bool isGenerating: false
    property bool isPublishing: false
    property bool showConfigView: false
    property string statusBannerText: ""
    property color statusBannerColor: "#93C5FD"
    property string lastCardsDir: ""
    property int generatedCardCount: 0

    // 平台勾选状态
    property bool chkWechat: true
    property bool chkX: true
    property bool chkToutiao: true
    property bool chkDouyin: true

    // 草稿数据（内存同步编辑）
    property var draftsData: ({
        "wechat": { "title": "", "desc": "", "body": "" },
        "x": { "title": "", "desc": "", "body": "" },
        "toutiao": { "title": "", "desc": "", "body": "" },
        "douyin": { "title": "", "desc": "", "tags": "", "body": "", "slides": [] }
    })

    // 平台状态跟踪 { wechat: { status, message }, ... }
    property var platformStatuses: ({})

    // 平台配置缓存
    property var allConfigs: ({})

    function platformDisplayName(plat) {
        if (plat === "wechat") return "微信公众号"
        if (plat === "x") return "X (Twitter)"
        if (plat === "toutiao") return "今日头条"
        if (plat === "douyin") return "抖音图文"
        return plat
    }

    function openForItem(item) {
        currentItem = item || {}
        activeReqId = "pub_" + Date.now().toString(36)
        activePlatform = "wechat"
        showConfigView = false
        isGenerating = true
        isPublishing = false
        generatedCardCount = 0
        lastCardsDir = ""
        statusBannerText = "⏳ 正在调用 AI 为四大平台自动编写差异化标题、描述与正文..."
        statusBannerColor = "#FFD700"
        platformStatuses = ({})

        if (bridge) {
            allConfigs = bridge.getAllPublishConfigs()
            loadExistingRecords()
            loadConfigInputsForPlatform(activePlatform)
            bridge.generatePublishDrafts(activeReqId, currentItem)
        }
        visible = true
    }

    function loadExistingRecords() {
        if (!bridge || !currentItem.sourceType || !currentItem.sourceId) return
        var recs = bridge.getPublishRecords(currentItem.sourceType, String(currentItem.sourceId), 20)
        var map = ({})
        for (var i = 0; i < recs.length; ++i) {
            var r = recs[i]
            map[r.platform] = {
                "status": r.status,
                "message": r.errorMsg && r.errorMsg.length > 0 ? r.errorMsg : ("已记录 (" + r.status + " · " + r.publishedAt + ")")
            }
        }
        platformStatuses = map
    }

    function syncInputsFromDraft(plat) {
        var d = draftsData[plat] || ({})
        editTitle.text = d.title || ""
        editDesc.text = d.desc || ""
        editBody.text = d.body || ""
        editTags.text = d.tags || ""
    }

    function saveInputsToDraft(plat) {
        var copy = JSON.parse(JSON.stringify(draftsData))
        if (!copy[plat]) copy[plat] = ({})
        copy[plat].title = editTitle.text
        copy[plat].desc = editDesc.text
        copy[plat].body = editBody.text
        if (plat === "douyin") {
            copy[plat].tags = editTags.text
            var rawSlides = editBody.text.split(/\n\s*\n/)
            var cleanSlides = []
            for (var i = 0; i < rawSlides.length; ++i) {
                var s = rawSlides[i].trim()
                if (s.length > 0) cleanSlides.push(s)
            }
            copy[plat].slides = cleanSlides
        }
        draftsData = copy
    }

    function switchPlatform(plat) {
        saveInputsToDraft(activePlatform)
        activePlatform = plat
        syncInputsFromDraft(plat)
        loadConfigInputsForPlatform(plat)
    }

    function loadConfigInputsForPlatform(plat) {
        var c = (allConfigs && allConfigs[plat]) ? allConfigs[plat] : ({})
        if (plat === "wechat") {
            cfgWxAppId.text = c.appId || ""
            cfgWxAppSecret.text = c.appSecret || ""
            cfgWxAuthor.text = c.author || "GoldPriceBar Agent"
            cfgWxThumbId.text = c.thumbMediaId || ""
            cfgWxModeCombo.currentIndex = (c.defaultMode === "publish") ? 1 : 0
        } else if (plat === "x") {
            cfgXAuthCombo.currentIndex = (c.authMode === "oauth2_bearer") ? 1 : 0
            cfgXApiKey.text = c.apiKey || ""
            cfgXApiSecret.text = c.apiSecret || ""
            cfgXAccessToken.text = c.accessToken || ""
            cfgXAccessSecret.text = c.accessTokenSecret || ""
            cfgXBearer.text = c.bearerToken || ""
        } else {
            cfgRpaDispatchCombo.currentIndex = (c.dispatchMode === "rpa") ? 1 : 0
            cfgRpaModeCombo.currentIndex = (c.defaultMode === "publish") ? 1 : 0
            cfgRpaPython.text = c.pythonPath || "python"
            cfgRpaUrl.text = c.creatorUrl || (plat === "douyin"
                ? "https://creator.douyin.com/creator-micro/content/upload?default-tab=3"
                : "https://mp.toutiao.com/profile_v4/graphic/publish")
        }
    }

    function saveCurrentPlatformConfig() {
        if (!bridge) return
        var cfg = ({})
        if (activePlatform === "wechat") {
            cfg = {
                "appId": cfgWxAppId.text.trim(),
                "appSecret": cfgWxAppSecret.text.trim(),
                "author": cfgWxAuthor.text.trim(),
                "thumbMediaId": cfgWxThumbId.text.trim(),
                "defaultMode": (cfgWxModeCombo.currentIndex === 1) ? "publish" : "draft"
            }
        } else if (activePlatform === "x") {
            cfg = {
                "authMode": (cfgXAuthCombo.currentIndex === 1) ? "oauth2_bearer" : "oauth1",
                "apiKey": cfgXApiKey.text.trim(),
                "apiSecret": cfgXApiSecret.text.trim(),
                "accessToken": cfgXAccessToken.text.trim(),
                "accessTokenSecret": cfgXAccessSecret.text.trim(),
                "bearerToken": cfgXBearer.text.trim(),
                "defaultMode": "publish"
            }
        } else {
            cfg = {
                "dispatchMode": (cfgRpaDispatchCombo.currentIndex === 1) ? "rpa" : "assist",
                "defaultMode": (cfgRpaModeCombo.currentIndex === 1) ? "publish" : "draft",
                "pythonPath": cfgRpaPython.text.trim(),
                "creatorUrl": cfgRpaUrl.text.trim(),
                "headless": false
            }
        }
        if (bridge.savePublishConfig(activePlatform, cfg)) {
            allConfigs = bridge.getAllPublishConfigs()
            statusBannerText = "✅ 已保存 " + platformDisplayName(activePlatform) + " 发布配置（保存在本地 SQLite 数据库中）"
            statusBannerColor = "#52C41A"
            showConfigView = false
        }
    }

    function triggerPublish(platforms) {
        if (!bridge || platforms.length === 0 || isPublishing) return
        saveInputsToDraft(activePlatform)
        isPublishing = true
        statusBannerText = "🚀 正在向 " + platforms.join(", ") + " 分发内容..."
        statusBannerColor = "#FFD700"
        bridge.publishItemToPlatforms(activeReqId, currentItem, draftsData, platforms, "")
    }

    Connections {
        target: bridge
        function onPublishDraftsGenerated(reqId, ok, drafts, noteOrErr) {
            if (reqId !== modalRoot.activeReqId) return
            modalRoot.isGenerating = false
            if (drafts) {
                modalRoot.draftsData = drafts
                modalRoot.syncInputsFromDraft(modalRoot.activePlatform)
            }
            modalRoot.statusBannerText = noteOrErr || (ok ? "✅ 已生成多平台文案与描述" : "⚠️ 生成异常")
            modalRoot.statusBannerColor = ok ? "#6EE7B7" : "#FFB86C"
        }

        function onPublishCardsGenerated(reqId, imgPaths, coverPath, dirPath) {
            if (reqId !== modalRoot.activeReqId) return
            modalRoot.generatedCardCount = imgPaths ? imgPaths.length : 0
            modalRoot.lastCardsDir = dirPath || ""
            modalRoot.statusBannerText = "🎨 已生成 " + modalRoot.generatedCardCount + " 张图文卡片 PNG 与公众号封面图"
            modalRoot.statusBannerColor = "#6EE7B7"
        }

        function onPublishPlatformFinished(reqId, plat, ok, status, msg, extId) {
            if (reqId !== modalRoot.activeReqId) return
            modalRoot.isPublishing = false
            var stCopy = JSON.parse(JSON.stringify(modalRoot.platformStatuses))
            stCopy[plat] = { "status": status, "message": msg, "externalId": extId }
            modalRoot.platformStatuses = stCopy
            modalRoot.statusBannerText = (ok ? "✅ " : "⚠️ ") + modalRoot.platformDisplayName(plat) + ": " + msg
            modalRoot.statusBannerColor = ok ? "#52C41A" : "#FF7875"
        }
    }

    MouseArea { anchors.fill: parent } // 阻挡底层点击

    Rectangle {
        width: Math.min(parent.width - 36, 900)
        height: Math.min(parent.height - 28, 660)
        anchors.centerIn: parent
        radius: 10
        color: "#1A1B26"
        border.color: "#3F4259"
        border.width: 1

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 16
            spacing: 10

            // 顶部标题栏
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Text {
                    text: "🚀 一键多平台内容编排与发布"
                    color: "#FFFFFF"
                    font.pixelSize: 15
                    font.bold: true
                }

                Rectangle {
                    height: 20
                    radius: 4
                    color: "#222638"
                    border.color: "#384160"
                    border.width: 1
                    implicitWidth: srcLbl.implicitWidth + 12
                    Layout.maximumWidth: 320
                    Text {
                        id: srcLbl
                        anchors.centerIn: parent
                        text: modalRoot.currentItem.title || "未命名条目"
                        color: "#93C5FD"
                        font.pixelSize: 10
                        elide: Text.ElideRight
                    }
                }

                Item { Layout.fillWidth: true }

                Button {
                    text: modalRoot.isGenerating ? "⏳ 生成中..." : "✨ AI 重写四平台描述"
                    enabled: !modalRoot.isGenerating
                    font.pixelSize: 11
                    contentItem: Text {
                        text: parent.text
                        color: "#FFD700"
                        font.pixelSize: 11
                        font.bold: true
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#3D3418" : "#282312"
                        border.color: "#7A621B"
                        border.width: 1
                    }
                    onClicked: {
                        if (bridge) {
                            modalRoot.isGenerating = true
                            modalRoot.statusBannerText = "⏳ 正在重新生成四平台标题与自动描述..."
                            modalRoot.statusBannerColor = "#FFD700"
                            bridge.generatePublishDrafts(modalRoot.activeReqId, modalRoot.currentItem)
                        }
                    }
                }

                Button {
                    text: "🎨 生成卡片PNG"
                    font.pixelSize: 11
                    contentItem: Text {
                        text: parent.text
                        color: "#A7F3D0"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 4
                        color: parent.hovered ? "#1B3B2B" : "#13281E"
                        border.color: "#2E6948"
                        border.width: 1
                    }
                    onClicked: {
                        modalRoot.saveInputsToDraft(modalRoot.activePlatform)
                        if (bridge) {
                            bridge.generatePublishCards(modalRoot.activeReqId, modalRoot.currentItem, modalRoot.draftsData.douyin || ({}))
                        }
                    }
                }

                Rectangle {
                    width: 24
                    height: 24
                    radius: 12
                    color: pubCloseMouse.containsMouse ? "#E84A5F" : "#282938"
                    border.color: pubCloseMouse.containsMouse ? "#FF6B6B" : "#3D3E54"
                    border.width: 1
                    Text { anchors.centerIn: parent; text: "✕"; color: "#D0D0E0"; font.pixelSize: 11; font.bold: true }
                    MouseArea {
                        id: pubCloseMouse
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: modalRoot.visible = false
                    }
                }
            }

            // 状态提示横幅
            Rectangle {
                Layout.fillWidth: true
                height: 28
                radius: 4
                color: "#13141D"
                border.color: "#292B3D"
                border.width: 1

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 10
                    spacing: 8

                    Text {
                        text: modalRoot.statusBannerText
                        color: modalRoot.statusBannerColor
                        font.pixelSize: 11
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }

                    Text {
                        visible: modalRoot.lastCardsDir.length > 0
                        text: "📂 打开卡片目录"
                        color: "#8AB4F8"
                        font.pixelSize: 10
                        font.bold: true
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: if (bridge) bridge.openPublishCardsDir()
                        }
                    }
                }
            }

            // 四大平台选项卡 + 勾选框 + 实时状态
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Repeater {
                    model: [
                        { "id": "wechat",  "icon": "📱", "name": "微信公众号" },
                        { "id": "x",       "icon": "𝕏",  "name": "X (Twitter)" },
                        { "id": "toutiao", "icon": "📰", "name": "今日头条" },
                        { "id": "douyin",  "icon": "🎵", "name": "抖音图文" }
                    ]
                    delegate: Rectangle {
                        Layout.fillWidth: true
                        height: 36
                        radius: 6
                        property bool isActive: modalRoot.activePlatform === modelData.id
                        property bool isChecked: (modelData.id === "wechat") ? modalRoot.chkWechat : ((modelData.id === "x") ? modalRoot.chkX : ((modelData.id === "toutiao") ? modalRoot.chkToutiao : modalRoot.chkDouyin))
                        property var stObj: modalRoot.platformStatuses[modelData.id]

                        color: isActive ? "#232942" : "#161722"
                        border.color: isActive ? "#4D7CFE" : "#2D3044"
                        border.width: isActive ? 2 : 1

                        RowLayout {
                            anchors.fill: parent
                            anchors.leftMargin: 8
                            anchors.rightMargin: 8
                            spacing: 6

                            Rectangle {
                                width: 16
                                height: 16
                                radius: 3
                                color: isChecked ? "#E5B842" : "#12131C"
                                border.color: isChecked ? "#FFD700" : "#4B4E68"
                                border.width: 1
                                Text {
                                    anchors.centerIn: parent
                                    text: "✓"
                                    color: "#16161A"
                                    font.pixelSize: 10
                                    font.bold: true
                                    visible: isChecked
                                }
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: {
                                        if (modelData.id === "wechat") modalRoot.chkWechat = !modalRoot.chkWechat
                                        else if (modelData.id === "x") modalRoot.chkX = !modalRoot.chkX
                                        else if (modelData.id === "toutiao") modalRoot.chkToutiao = !modalRoot.chkToutiao
                                        else modalRoot.chkDouyin = !modalRoot.chkDouyin
                                    }
                                }
                            }

                            Text {
                                text: modelData.icon + " " + modelData.name
                                color: isActive ? "#FFFFFF" : "#C0C2D4"
                                font.pixelSize: 11
                                font.bold: isActive
                                Layout.fillWidth: true
                                MouseArea {
                                    anchors.fill: parent
                                    cursorShape: Qt.PointingHandCursor
                                    onClicked: modalRoot.switchPlatform(modelData.id)
                                }
                            }

                            Text {
                                visible: !!stObj
                                text: stObj ? (stObj.status === "SUCCESS" ? "✅" : (stObj.status === "DRAFT" ? "📝" : (stObj.status === "ASSISTED" ? "📋" : "❌"))) : ""
                                font.pixelSize: 11
                            }
                        }
                    }
                }

                Button {
                    text: modalRoot.showConfigView ? "← 返回编辑" : "⚙️ 凭据/模式"
                    font.pixelSize: 11
                    contentItem: Text {
                        text: parent.text
                        color: modalRoot.showConfigView ? "#FFD700" : "#D0D2E2"
                        font.pixelSize: 11
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                    background: Rectangle {
                        radius: 6
                        color: modalRoot.showConfigView ? "#332B15" : "#222433"
                        border.color: modalRoot.showConfigView ? "#80661A" : "#383B50"
                        border.width: 1
                    }
                    onClicked: {
                        if (!modalRoot.showConfigView) {
                            modalRoot.loadConfigInputsForPlatform(modalRoot.activePlatform)
                        }
                        modalRoot.showConfigView = !modalRoot.showConfigView
                    }
                }
            }

            // ====================================================
            // 主编辑区（内容文案 & 自动描述）
            // ====================================================
            ColumnLayout {
                visible: !modalRoot.showConfigView
                Layout.fillWidth: true
                Layout.fillHeight: true
                spacing: 8

                // 标题栏（X 不显示单独标题）
                RowLayout {
                    visible: modalRoot.activePlatform !== "x"
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "发布标题:"; color: "#C0C1D4"; font.pixelSize: 11; width: 78 }
                    TextField {
                        id: editTitle
                        Layout.fillWidth: true
                        color: "#FFFFFF"
                        placeholderText: "AI 自动生成的平台适配标题"
                        background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" }
                    }
                }

                // 自动生成的描述 / 摘要 / X推文
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 4

                    RowLayout {
                        Layout.fillWidth: true
                        Text {
                            text: modalRoot.activePlatform === "x"
                                ? "X 推文内容与自动描述 (保留原文链接与英文标签):"
                                : (modalRoot.activePlatform === "wechat"
                                    ? "公众号自动描述/摘要 (digest，同步写入草稿描述栏):"
                                    : (modalRoot.activePlatform === "douyin"
                                        ? "抖音作品自动描述文案 (含引导互动与话题标签):"
                                        : "今日头条导语 / 微头条描述:"))
                            color: "#8AB4F8"
                            font.pixelSize: 11
                            font.bold: true
                        }
                        Item { Layout.fillWidth: true }
                        Text {
                            visible: modalRoot.activePlatform === "x"
                            property int xLen: bridge ? bridge.estimateXLength(editDesc.text) : editDesc.text.length
                            text: "等效字符: " + xLen + " / 280"
                            color: xLen > 280 ? "#FF4D4F" : "#6EE7B7"
                            font.pixelSize: 10
                            font.bold: true
                        }
                    }

                    ScrollView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: modalRoot.activePlatform === "x" ? 160 : 68
                        TextArea {
                            id: editDesc
                            color: "#FFFFFF"
                            wrapMode: Text.Wrap
                            font.pixelSize: 11
                            background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" }
                        }
                    }
                }

                // 抖音专属话题标签行
                RowLayout {
                    visible: modalRoot.activePlatform === "douyin"
                    Layout.fillWidth: true
                    spacing: 8
                    Text { text: "话题标签:"; color: "#C0C1D4"; font.pixelSize: 11; width: 78 }
                    TextField {
                        id: editTags
                        Layout.fillWidth: true
                        color: "#FFD700"
                        placeholderText: "#开源项目 #GitHub #程序员"
                        background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" }
                    }
                }

                // 正文或卡片内容（X 只需上面一个框）
                ColumnLayout {
                    visible: modalRoot.activePlatform !== "x"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 4

                    Text {
                        text: modalRoot.activePlatform === "douyin"
                            ? "图文卡片逐页文案 (空行分隔每一张生成的 1080×1440 PNG 卡片):"
                            : (modalRoot.activePlatform === "wechat"
                                ? "公众号正文 (Markdown，提交草稿时自动转为精美内联 HTML):"
                                : "今日头条正文内容:")
                        color: "#C0C1D4"
                        font.pixelSize: 11
                    }

                    ScrollView {
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        TextArea {
                            id: editBody
                            color: "#E2E4F0"
                            wrapMode: Text.Wrap
                            font.family: "Consolas, 'Microsoft YaHei UI', monospace"
                            font.pixelSize: 11
                            background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" }
                        }
                    }
                }

                Item {
                    visible: modalRoot.activePlatform === "x"
                    Layout.fillHeight: true
                }
            }

            // ====================================================
            // 平台凭据与模式设置视图
            // ====================================================
            ScrollView {
                visible: modalRoot.showConfigView
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true

                ColumnLayout {
                    width: parent.width - 12
                    spacing: 10

                    Text {
                        text: "⚙️ 配置【" + modalRoot.platformDisplayName(modalRoot.activePlatform) + "】发布参数（本地存储在 SQLite 中）"
                        color: "#FFD700"
                        font.pixelSize: 12
                        font.bold: true
                    }

                    // 微信公众号配置
                    ColumnLayout {
                        visible: modalRoot.activePlatform === "wechat"
                        Layout.fillWidth: true
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "AppID:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgWxAppId; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "AppSecret:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgWxAppSecret; Layout.fillWidth: true; echoMode: TextInput.Password; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "作者署名:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgWxAuthor; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "封面MediaID:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgWxThumbId; Layout.fillWidth: true; placeholderText: "可留空：将自动渲染 900×383 封面图并上传获取 media_id"; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "默认动作:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            ComboBox { id: cfgWxModeCombo; Layout.fillWidth: true; model: ["存草稿箱 (draft/add，个人号可用，推荐)", "提交群发发布 (freepublish，需认证号)"] }
                        }
                        Text {
                            text: "💡 提示：请在微信公众平台「设置与开发 → 基本配置」把当前电脑公网 IP 加入 IP 白名单，微信 API 将直连不走代理。"
                            color: "#8E90A4"; font.pixelSize: 10; wrapMode: Text.Wrap; Layout.fillWidth: true
                        }
                    }

                    // X 配置
                    ColumnLayout {
                        visible: modalRoot.activePlatform === "x"
                        Layout.fillWidth: true
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "鉴权方式:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            ComboBox { id: cfgXAuthCombo; Layout.fillWidth: true; model: ["OAuth 1.0a User Context (4项密钥，永久有效推荐)", "OAuth 2.0 User Access Token (Bearer)"] }
                        }
                        RowLayout {
                            visible: cfgXAuthCombo.currentIndex === 0
                            Layout.fillWidth: true
                            Text { text: "API Key:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            TextField { id: cfgXApiKey; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            visible: cfgXAuthCombo.currentIndex === 0
                            Layout.fillWidth: true
                            Text { text: "API Secret:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            TextField { id: cfgXApiSecret; Layout.fillWidth: true; echoMode: TextInput.Password; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            visible: cfgXAuthCombo.currentIndex === 0
                            Layout.fillWidth: true
                            Text { text: "Access Token:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            TextField { id: cfgXAccessToken; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            visible: cfgXAuthCombo.currentIndex === 0
                            Layout.fillWidth: true
                            Text { text: "Access Secret:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            TextField { id: cfgXAccessSecret; Layout.fillWidth: true; echoMode: TextInput.Password; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            visible: cfgXAuthCombo.currentIndex === 1
                            Layout.fillWidth: true
                            Text { text: "Bearer Token:"; color: "#C0C1D4"; font.pixelSize: 11; width: 120 }
                            TextField { id: cfgXBearer; Layout.fillWidth: true; echoMode: TextInput.Password; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        Text {
                            text: "💡 提示：X 接口会自动沿用系统设置里的代理（如 127.0.0.1:7897），无需额外配置代理。"
                            color: "#8E90A4"; font.pixelSize: 10; wrapMode: Text.Wrap; Layout.fillWidth: true
                        }
                    }

                    // 头条 / 抖音配置
                    ColumnLayout {
                        visible: modalRoot.activePlatform === "toutiao" || modalRoot.activePlatform === "douyin"
                        Layout.fillWidth: true
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "分发方式:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            ComboBox { id: cfgRpaDispatchCombo; Layout.fillWidth: true; model: ["一键半自动 (生成卡片PNG + 自动复制描述 + 打开创作后台，零依赖)", "Playwright 全自动填表 (需安装 playwright 并首次扫码保存登录态)"] }
                        }
                        RowLayout {
                            visible: cfgRpaDispatchCombo.currentIndex === 1
                            Layout.fillWidth: true
                            Text { text: "RPA 目标动作:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            ComboBox { id: cfgRpaModeCombo; Layout.fillWidth: true; model: ["自动填表并存草稿 (推荐防风控)", "自动填表并点击发布"] }
                        }
                        RowLayout {
                            visible: cfgRpaDispatchCombo.currentIndex === 1
                            Layout.fillWidth: true
                            Text { text: "Python 路径:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgRpaPython; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                        RowLayout {
                            Layout.fillWidth: true
                            Text { text: "创作者后台URL:"; color: "#C0C1D4"; font.pixelSize: 11; width: 110 }
                            TextField { id: cfgRpaUrl; Layout.fillWidth: true; color: "#FFF"; background: Rectangle { radius: 4; color: "#12131B"; border.color: "#323548" } }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        Item { Layout.fillWidth: true }
                        Button {
                            text: "💾 保存平台配置"
                            font.pixelSize: 11
                            font.bold: true
                            contentItem: Text { text: parent.text; color: "#16161A"; font.bold: true; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                            background: Rectangle { radius: 4; color: parent.hovered ? "#F5C842" : "#E5B842" }
                            onClicked: modalRoot.saveCurrentPlatformConfig()
                        }
                    }
                }
            }

            Rectangle { Layout.fillWidth: true; height: 1; color: "#2D2F42" }

            // 底部动作栏
            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Button {
                    text: "📋 复制当前平台文案"
                    font.pixelSize: 11
                    contentItem: Text { text: parent.text; color: "#D0D2E2"; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    background: Rectangle { radius: 4; color: parent.hovered ? "#323447" : "#222433"; border.color: "#3E4158"; border.width: 1 }
                    onClicked: {
                        modalRoot.saveInputsToDraft(modalRoot.activePlatform)
                        var d = modalRoot.draftsData[modalRoot.activePlatform] || ({})
                        var txt = (modalRoot.activePlatform === "x")
                                    ? (d.desc || "")
                                    : ((d.title || "") + "\n\n" + (d.desc || "") + "\n\n" + (d.body || ""))
                        if (bridge) bridge.copyToClipboard(txt)
                        modalRoot.statusBannerText = "✅ 已复制【" + modalRoot.platformDisplayName(modalRoot.activePlatform) + "】完整文案与描述到剪贴板"
                        modalRoot.statusBannerColor = "#6EE7B7"
                    }
                }

                Item { Layout.fillWidth: true }

                Button {
                    text: "关闭"
                    font.pixelSize: 11
                    contentItem: Text { text: parent.text; color: "#B8B9CC"; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    background: Rectangle { radius: 4; color: parent.hovered ? "#35374A" : "#242533"; border.color: "#3F4259"; border.width: 1 }
                    onClicked: modalRoot.visible = false
                }

                Button {
                    text: "🚀 仅发布【" + modalRoot.platformDisplayName(modalRoot.activePlatform) + "】"
                    enabled: !modalRoot.isPublishing && !modalRoot.isGenerating
                    font.pixelSize: 11
                    contentItem: Text { text: parent.text; color: "#FFFFFF"; font.bold: true; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    background: Rectangle { radius: 4; color: parent.hovered ? "#2B6CB0" : "#1E4E8C" }
                    onClicked: modalRoot.triggerPublish([modalRoot.activePlatform])
                }

                Button {
                    text: modalRoot.isPublishing ? "⏳ 分发中..." : "🚀 一键发布勾选平台"
                    enabled: !modalRoot.isPublishing && !modalRoot.isGenerating
                    font.pixelSize: 11
                    font.bold: true
                    contentItem: Text { text: parent.text; color: "#16161A"; font.bold: true; font.pixelSize: 11; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                    background: Rectangle { radius: 4; color: parent.hovered ? "#F5C842" : "#E5B842" }
                    onClicked: {
                        var list = []
                        if (modalRoot.chkWechat) list.push("wechat")
                        if (modalRoot.chkX) list.push("x")
                        if (modalRoot.chkToutiao) list.push("toutiao")
                        if (modalRoot.chkDouyin) list.push("douyin")
                        if (list.length === 0) {
                            modalRoot.statusBannerText = "⚠️ 请至少勾选一个目标平台"
                            modalRoot.statusBannerColor = "#FFB86C"
                            return
                        }
                        modalRoot.triggerPublish(list)
                    }
                }
            }
        }
    }
}
