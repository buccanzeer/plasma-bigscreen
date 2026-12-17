/*
 * SPDX-FileCopyrightText: 2026 buccanzeer <github@pirate.nz>
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

import QtQuick
import QtQuick.Layouts

import org.kde.kirigami as Kirigami
import org.kde.bigscreen as Bigscreen

Bigscreen.ScrollablePage {
    id: root

    title: i18n("Input suppression")

    leftPadding: Kirigami.Units.smallSpacing
    topPadding: Kirigami.Units.smallSpacing
    rightPadding: Kirigami.Units.smallSpacing
    bottomPadding: Kirigami.Units.smallSpacing

    readonly property bool suppressionAvailable: kcm.serviceAvailable && kcm.enabled && kcm.gameControllerEnabled
    readonly property bool applicationRulesEnabled: suppressionAvailable && kcm.autoSuppressInput
    readonly property var applications: Array.from(kcm.applications).filter(application =>
        root.showAllApps
        || kcm.observedControllerApplications.includes(application.id)
        || kcm.focusAwareApplications.includes(application.id))
    readonly property var selectedApplication: applications.find(application => application.id === preferredApplicationId)
        || applications.find(application => kcm.focusAwareApplications.includes(application.id))
        || applications[0]

    property bool showAllApps: false
    property string preferredApplicationId: ""
    property bool restoreApplicationFocus: false
    property bool clearHistoryFailed: false

    onActiveFocusChanged: {
        if (activeFocus) {
            const target = restoreApplicationFocus && focusApplicationDelegate.visible && focusApplicationDelegate.enabled
                ? focusApplicationDelegate : autoSuppressDelegate;
            restoreApplicationFocus = false;
            target.forceActiveFocus();
        }
    }

    ColumnLayout {
        spacing: 0
        KeyNavigation.left: root.KeyNavigation.left

        Bigscreen.SwitchDelegate {
            id: autoSuppressDelegate
            text: i18n("Automatic input suppression")
            description: i18n("Stop controller navigation while another app is using a controller")
            checked: kcm.autoSuppressInput
            enabled: root.suppressionAvailable
            KeyNavigation.up: root.KeyNavigation.up
            KeyNavigation.down: showAllApplicationsDelegate.downDelegate

            onClicked: {
                kcm.autoSuppressInput = !kcm.autoSuppressInput;
                checked = Qt.binding(() => kcm.autoSuppressInput);
            }
        }

        Bigscreen.SwitchDelegate {
            id: showAllApplicationsDelegate
            text: i18n("Show all apps")
            description: i18n("Include apps that have never used a controller.")
            visible: kcm.focusRulesAvailable
            enabled: root.applicationRulesEnabled

            property Item upDelegate: (visible && enabled) ? showAllApplicationsDelegate : autoSuppressDelegate
            property Item downDelegate: (visible && enabled) ? showAllApplicationsDelegate : focusApplicationDelegate.downDelegate
            KeyNavigation.up: autoSuppressDelegate
            KeyNavigation.down: focusApplicationDelegate.downDelegate

            // Both the switch thumb and the row should toggle this view.
            onClicked: {
                root.showAllApps = !root.showAllApps;
                checked = Qt.binding(() => root.showAllApps);
            }
            checked: root.showAllApps
        }

        Bigscreen.TextDelegate {
            visible: kcm.focusRulesAvailable && !root.showAllApps && root.applications.length === 0
            text: i18n("No controller apps found")
            description: i18n("Open an app that uses a controller, or turn on Show all apps.")
        }

        Bigscreen.ButtonDelegate {
            id: focusApplicationDelegate
            text: i18n("Application")
            description: root.selectedApplication?.name ?? ""
            visible: kcm.focusRulesAvailable && !!root.selectedApplication
            enabled: root.applicationRulesEnabled

            property Item upDelegate: (visible && enabled) ? focusApplicationDelegate : showAllApplicationsDelegate.upDelegate
            property Item downDelegate: (visible && enabled) ? focusApplicationDelegate : clearHistoryDelegate.availableDelegate
            KeyNavigation.up: showAllApplicationsDelegate.upDelegate
            KeyNavigation.down: focusRuleDelegate

            onClicked: {
                root.restoreApplicationFocus = true;
                kcm.push(applicationPicker.createObject(root));
            }
        }

        Bigscreen.SwitchDelegate {
            id: focusRuleDelegate
            text: i18n("Ignore this application in the background")
            description: i18n("Allow controller navigation while this app is unfocused. The app may still respond to the controller.")
            visible: focusApplicationDelegate.visible
            enabled: focusApplicationDelegate.enabled
            checked: !!root.selectedApplication && kcm.focusAwareApplications.includes(root.selectedApplication.id)

            KeyNavigation.up: focusApplicationDelegate.upDelegate
            KeyNavigation.down: clearHistoryDelegate.availableDelegate

            onClicked: {
                const application = root.selectedApplication.id;
                kcm.setFocusAwareApplication(application, !kcm.focusAwareApplications.includes(application));
                checked = Qt.binding(() => !!root.selectedApplication && kcm.focusAwareApplications.includes(root.selectedApplication.id));
            }
        }

        Bigscreen.ButtonDelegate {
            id: clearHistoryDelegate
            text: i18n("Clear application history")
            description: i18n("Saved exceptions stay in the list. Apps can be observed again when they use a controller.")
            visible: kcm.focusRulesAvailable
            enabled: kcm.serviceAvailable

            readonly property Item availableDelegate: (visible && enabled) ? clearHistoryDelegate : null
            KeyNavigation.up: focusRuleDelegate.visible && focusRuleDelegate.enabled
                ? focusRuleDelegate : showAllApplicationsDelegate.upDelegate

            onClicked: root.clearHistoryFailed = !kcm.clearControllerApplicationHistory()
        }

        Bigscreen.TextDelegate {
            visible: clearHistoryDelegate.visible && root.clearHistoryFailed
            text: i18n("Could not clear application history")
        }
    }

    Component {
        id: applicationPicker

        Bigscreen.ScrollablePage {
            id: picker

            title: i18n("Applications")
            background: null
            Kirigami.Theme.colorSet: Kirigami.Theme.Window
            leftPadding: root.leftPadding
            topPadding: root.topPadding
            rightPadding: root.rightPadding
            bottomPadding: root.bottomPadding

            onActiveFocusChanged: {
                if (activeFocus) {
                    list.forceActiveFocus();
                    Qt.callLater(list.revealCurrentApplication);
                }
            }

            ListView {
                id: list
                model: root.applications
                spacing: Kirigami.Units.smallSpacing
                clip: true
                keyNavigationEnabled: true
                KeyNavigation.up: picker.KeyNavigation.up
                KeyNavigation.left: picker.KeyNavigation.left

                function revealCurrentApplication() {
                    if (picker.activeFocus && height > 0 && currentIndex >= 0) {
                        forceLayout();
                        positionViewAtIndex(currentIndex, ListView.Contain);
                    }
                }

                function selectCurrentApplication() {
                    currentIndex = Math.max(0, root.applications.findIndex(application => application.id === root.selectedApplication?.id));
                    revealCurrentApplication();
                }

                onHeightChanged: Qt.callLater(revealCurrentApplication)
                onModelChanged: Qt.callLater(selectCurrentApplication)
                Component.onCompleted: Qt.callLater(selectCurrentApplication)

                delegate: Bigscreen.ButtonDelegate {
                    required property var modelData
                    width: ListView.view.width
                    text: modelData.name
                    raisedBackground: false
                    focus: ListView.isCurrentItem

                    trailing: Kirigami.Icon {
                        visible: modelData.id === root.selectedApplication?.id
                        source: "checkmark"
                        implicitWidth: Kirigami.Units.iconSizes.medium
                        implicitHeight: Kirigami.Units.iconSizes.medium
                    }

                    onClicked: {
                        root.preferredApplicationId = modelData.id;
                        kcm.pop();
                    }
                }
            }
        }
    }
}
