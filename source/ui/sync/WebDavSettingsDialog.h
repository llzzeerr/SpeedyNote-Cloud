#pragma once

// ============================================================================
// WebDavSettingsDialog - Configure the WebDAV server and sync schedule
// ============================================================================

#include "../../sync/WebDavSyncManager.h"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

class WebDavSettingsDialog : public QDialog {
    Q_OBJECT

public:
    explicit WebDavSettingsDialog(QWidget* parent = nullptr);

    /// Hide the on-screen keyboard before closing; see the implementation for
    /// why tablets need the extra round-trip.
    void done(int result) override;

private slots:
    void testConnection();
    void onAccepted();

private:
    Sync::WebDavSettings settingsFromUi() const;
    void loadSettings();

    QCheckBox* m_enabledCheck = nullptr;
    QLineEdit* m_urlEdit = nullptr;
    QLineEdit* m_userEdit = nullptr;
    QLineEdit* m_passwordEdit = nullptr;
    QCheckBox* m_showPasswordCheck = nullptr;
    QCheckBox* m_savePasswordCheck = nullptr;
    QCheckBox* m_allowInsecureCheck = nullptr;
    QSpinBox* m_intervalSpin = nullptr;
    QCheckBox* m_afterChangesCheck = nullptr;
    QCheckBox* m_startupCheck = nullptr;
    QComboBox* m_conflictCombo = nullptr;
    QPushButton* m_testButton = nullptr;
    QLabel* m_testStatus = nullptr;
    QLabel* m_libraryLabel = nullptr;
};
