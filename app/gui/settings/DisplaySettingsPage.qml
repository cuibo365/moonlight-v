import QtQuick 2.9
import "."
import "../theme"
import ".."

import StreamingPreferences 1.0
import SystemProperties 1.0

// 「显示」分类：画面怎么呈现在这块屏幕上 —— 窗口模式、垂直同步、帧同步，以及 HDR。
//
// 这些原本挤在「基本设置」里。那一页同时装着「传多少数据」（分辨率、帧率、码率）和
// 「怎么显示」两类完全不同的问题，加上 HDR 亮度那张大卡，一屏根本读不完。按用户找
// 设置时的问法拆开：调清晰度去基本设置，调全屏/撕裂/HDR 来这里。
Column {
    id: displayPage

    // 换界面语言时要重建窗口模式下拉的文案。信号由 SettingsView 转发过来 ——
    // 原来这段在基本设置页里，直接连的是 basicPage.languageChanged；搬过来之后那个 id
    // 不在本文件作用域里，Component.onCompleted 一执行就是 ReferenceError。
    signal languageChanged()

    width: parent ? parent.width : 0
    spacing: Theme.spaceLg

    SettingsCard {
        searchCategory: "display"
        title: qsTr("Display")

        SettingsRow {
            applicable: SystemProperties.hasDesktopEnvironment
            title: qsTr("Display mode")
            searchKeywords: "Display mode"
            searchFocusTarget: windowModeComboBox
            description: qsTr("Fullscreen generally provides the best performance, but borderless windowed may work better with features like macOS Spaces, Alt+Tab, screenshot tools, on-screen overlays, etc.")

            AutoResizingComboBox {
                id: windowModeComboBox
                maximumWidth: 260
                textRole: "text"
                enabled: !SystemProperties.rendererAlwaysFullScreen
                hoverEnabled: true

                function createModel() {
                    var model = Qt.createQmlObject('import QtQuick 2.0; ListModel {}', windowModeComboBox, '')

                    model.append({
                                     text: qsTr("Fullscreen"),
                                     val: StreamingPreferences.WM_FULLSCREEN
                                 })

                    model.append({
                                     text: qsTr("Borderless windowed"),
                                     val: StreamingPreferences.WM_FULLSCREEN_DESKTOP
                                 })

                    model.append({
                                     text: qsTr("Windowed"),
                                     val: StreamingPreferences.WM_WINDOWED
                                 })

                    // Set the recommended option based on the OS
                    for (var i = 0; i < model.count; i++) {
                        var thisWm = model.get(i).val;
                        if (thisWm === StreamingPreferences.recommendedFullScreenMode) {
                            model.get(i).text += " " + qsTr("(Recommended)")
                            model.move(i, 0, 1)
                            break
                        }
                    }

                    return model
                }

                // This is used on initialization and upon retranslation
                function reinitialize() {
                    if (!SystemProperties.hasDesktopEnvironment) {
                        // Do nothing if the control won't even be visible
                        return
                    }

                    model = createModel()
                    currentIndex = 0

                    // Set the current value based on the saved preferences
                    var savedWm = StreamingPreferences.windowMode
                    for (var i = 0; i < model.count; i++) {
                         var thisWm = model.get(i).val;
                         if (savedWm === thisWm) {
                             currentIndex = i
                             break
                         }
                    }

                }

                Component.onCompleted: {
                    reinitialize()
                    displayPage.languageChanged.connect(reinitialize)
                }

                onActivated: {
                    StreamingPreferences.windowMode = model.get(currentIndex).val
                }
            }
        }

        ToggleRow {
            title: qsTr("Stretch presentation")
            searchKeywords: "Stretch presentation"
            description: qsTr("Ignores both client and host PC aspect ratios, which is required for displaying Half-SBS (Side-By-Side) 3D signals to AR/XR devices that only support Full-SBS (usually 1920x1080 per eye, meaning a total resolution of 3840x1080)")
            checked: StreamingPreferences.ignoreAspectRatio
            onToggled: function(value) { StreamingPreferences.ignoreAspectRatio = value }
        }

        ToggleRow {
            id: vsyncToggle
            title: qsTr("V-Sync")
            searchKeywords: "V-Sync"
            description: qsTr("Disabling V-Sync allows sub-frame rendering latency, but it can display visible tearing")
            checked: StreamingPreferences.enableVsync
            onToggled: function(value) { StreamingPreferences.enableVsync = value }
        }

        ToggleRow {
            title: qsTr("Frame pacing")
            searchKeywords: "Frame pacing"
            description: StreamingPreferences.enableVsync
                         ? qsTr("Frame pacing reduces micro-stutter by delaying frames that come in too early")
                         : qsTr("Enable V-Sync to use frame pacing.")
            controlEnabled: StreamingPreferences.enableVsync
            checked: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
            onToggled: function(value) { StreamingPreferences.framePacing = value }
        }
    }

    // ================= 缩放算法（仅 Windows / D3D11）=================
    //
    // 这个下拉同时决定「用哪个渲染器」：选 bilinear(默认) 走原生 D3D11VA 渲染器
    // （一次 draw，采样交给纹理单元的硬件双线性，GPU 约 0.5 ms）；选其余任何滤波
    // 都走 PlD3D11Renderer，由 libplacebo 生成多抽头 shader（1080p→1465×824 实测：
    // spline16 约 8 ms、bicubic 约 9 ms、catmull_rom 约 15 ms、lanczos/spline36 约 20 ms）。
    // 切换会重建解码器，画面会闪一下（等一个关键帧），这是预期行为。
    SettingsCard {
        searchCategory: "display"
        searchKeywords: "Scaling filter scaler bilinear bicubic catmull_rom mitchell gaussian spline16 spline36 spline64 lanczos libplacebo"
        title: qsTr("Scaling")

        SettingsRow {
            applicable: Qt.platform.os === "windows"
            title: qsTr("Scaling filter")
            searchKeywords: "Scaling filter scaler"
            searchFocusTarget: scalerComboBox
            description: qsTr("\"Bilinear (Default)\" uses the native renderer and the GPU's texture units, which is the cheapest option. Other filters use libplacebo's multi-tap shaders for a sharper picture at the cost of extra GPU time, and switch the renderer when the stream restarts.")

            AutoResizingComboBox {
                id: scalerComboBox
                maximumWidth: 260
                textRole: "text"
                hoverEnabled: true

                // 第一个是「默认」= 原生渲染器，其余都是 libplacebo 的滤波。
                // 名字必须与 pld3d11.cpp 里 k_Scalers 表一致，否则会被判为未知并回退。
                function createModel() {
                    var model = Qt.createQmlObject('import QtQuick 2.0; ListModel {}', scalerComboBox, '')

                    model.append({
                                     text: qsTr("Bilinear (Default)"),
                                     val: "bilinear"
                                 })
                    model.append({ text: qsTr("Bicubic"), val: "bicubic" })
                    model.append({ text: qsTr("Mitchell-Netravali"), val: "mitchell" })
                    model.append({ text: qsTr("Catmull-Rom"), val: "catmull_rom" })
                    model.append({ text: qsTr("Gaussian"), val: "gaussian" })
                    model.append({ text: qsTr("Spline 16"), val: "spline16" })
                    model.append({ text: qsTr("Spline 36"), val: "spline36" })
                    model.append({ text: qsTr("Spline 64"), val: "spline64" })
                    model.append({ text: qsTr("Lanczos"), val: "lanczos" })
                    model.append({ text: qsTr("EWA Lanczos"), val: "ewa_lanczos" })
                    model.append({ text: qsTr("EWA Lanczos Sharp"), val: "ewa_lanczossharp" })

                    return model
                }

                // This is used on initialization and upon retranslation
                function reinitialize() {
                    model = createModel()
                    currentIndex = 0

                    var savedScaler = StreamingPreferences.videoScaler
                    for (var i = 0; i < model.count; i++) {
                        if (savedScaler === model.get(i).val) {
                            currentIndex = i
                            break
                        }
                    }
                }

                Component.onCompleted: {
                    reinitialize()
                    displayPage.languageChanged.connect(reinitialize)
                }

                onActivated: {
                    StreamingPreferences.videoScaler = model.get(currentIndex).val
                }

                // The overlay menu can change this while streaming, so follow
                // external changes instead of only reading it on creation.
                Connections {
                    target: StreamingPreferences
                    function onVideoScalerChanged() {
                        for (var i = 0; i < model.count; i++) {
                            if (StreamingPreferences.videoScaler === model.get(i).val) {
                                if (currentIndex !== i) {
                                    currentIndex = i
                                }
                                break
                            }
                        }
                    }
                }
            }
        }
    }

    // ================= HDR =================
    SettingsCard {
        searchCategory: "display"
        searchKeywords: "HDR brightness Peak brightness Minimum brightness Full-frame brightness"
        searchTarget: hdrCard
        title: qsTr("HDR")

        ToggleRow {
            title: qsTr("Enable HDR")
            searchKeywords: "Enable HDR"
            description: SystemProperties.supportsHdr ?
                             qsTr("The stream will be HDR-capable, but some games may require an HDR monitor on your host PC to enable HDR mode.")
                           :
                             qsTr("HDR streaming is not supported on this PC.")
            controlEnabled: SystemProperties.supportsHdr
            checked: SystemProperties.supportsHdr && StreamingPreferences.enableHdr
            onToggled: function(value) { StreamingPreferences.enableHdr = value }
        }

        SettingsRow {
            id: hdrModeRow
            title: qsTr("HDR format")
            searchKeywords: "HDR format"
            description: qsTr("HDR10 (PQ) is the standard HDR format. HLG offers better compatibility with SDR displays when HDR is not active on the host.")

            AutoResizingComboBox {
                id: hdrModeComboBox
                maximumWidth: 220
                textRole: "text"
                enabled: SystemProperties.supportsHdr && StreamingPreferences.enableHdr
                hoverEnabled: true

                model: ListModel {
                    id: hdrModeListModel
                    ListElement {
                        text: "HDR10 (PQ)"
                        val: 1
                    }
                    ListElement {
                        text: "HLG"
                        val: 2
                    }
                }

                Component.onCompleted: {
                    for (var i = 0; i < hdrModeListModel.count; i++) {
                        if (hdrModeListModel.get(i).val === StreamingPreferences.hdrMode) {
                            currentIndex = i
                            break
                        }
                    }
                }

                onActivated: {
                    if (enabled) {
                        StreamingPreferences.hdrMode = hdrModeListModel.get(currentIndex).val
                    }
                }
            }
        }

        // HDR 亮度卡片体量太大，原样保留在自己的文件里
        Item {
            width: parent.width
            // 同样不能用 visible，见 SettingsCard.hasVisibleContent 的注释
            visible: hdrModeRow.applicable
            height: visible ? hdrCard.height : 0

            HdrBrightnessCard {
                id: hdrCard
                width: parent.width
            }
        }
    }
}
