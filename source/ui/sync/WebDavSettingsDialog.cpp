#include "WebDavSettingsDialog.h"

#include "../../sync/WebDavClient.h"
#include "../../core/NotebookLibrary.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGuiApplication>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethod>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSslSocket>
#include <QTimer>
#include <QVBoxLayout>

using Sync::WebDavClient;
using Sync::WebDavSettings;
using Sync::WebDavSyncManager;

WebDavSettingsDialog::WebDavSettingsDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("WebDAV Sync"));
    resize(520, 430);

    auto* mainLayout = new QVBoxLayout(this);

    // Tablets get this dialog maximized; a scroll area keeps every control
    // reachable on a short screen instead of burying the buttons.
    auto* content = new QWidget(this);
    auto* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    mainLayout->addWidget(scroll, 1);

    auto* form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    m_enabledCheck = new QCheckBox(tr("Enable WebDAV sync"), this);
    form->addRow(QString(), m_enabledCheck);

    m_urlEdit = new QLineEdit(this);
    m_urlEdit->setPlaceholderText(
        QStringLiteral("https://cloud.example.com/remote.php/dav/files/user/Notes/"));
    form->addRow(tr("Server URL:"), m_urlEdit);

    m_userEdit = new QLineEdit(this);
    form->addRow(tr("Username:"), m_userEdit);

    m_passwordEdit = new QLineEdit(this);
    m_passwordEdit->setEchoMode(QLineEdit::Password);
    form->addRow(tr("Password:"), m_passwordEdit);

    auto* passwordRow = new QHBoxLayout();
    m_showPasswordCheck = new QCheckBox(tr("Show password"), this);
    m_savePasswordCheck = new QCheckBox(tr("Save password"), this);
    passwordRow->addWidget(m_showPasswordCheck);
    passwordRow->addWidget(m_savePasswordCheck);
    passwordRow->addStretch();
    form->addRow(QString(), passwordRow);

    m_allowInsecureCheck = new QCheckBox(
        tr("Allow HTTP and self-signed certificates (not recommended)"), this);
    form->addRow(QString(), m_allowInsecureCheck);

    m_intervalSpin = new QSpinBox(this);
    m_intervalSpin->setRange(0, 24 * 60);
    m_intervalSpin->setSuffix(tr(" min"));
    m_intervalSpin->setSpecialValueText(tr("Off"));
    form->addRow(tr("Auto-sync interval:"), m_intervalSpin);

    m_startupCheck = new QCheckBox(tr("Sync when SpeedyNote starts"), this);
    form->addRow(QString(), m_startupCheck);

    m_afterChangesCheck =
        new QCheckBox(tr("Sync automatically after saving a notebook"), this);
    m_afterChangesCheck->setToolTip(
        tr("Runs a sync about 15 seconds after a notebook is saved, so new and "
           "edited notebooks reach the server without pressing Sync."));
    form->addRow(QString(), m_afterChangesCheck);

    m_conflictCombo = new QComboBox(this);
    m_conflictCombo->addItem(tr("Ask me"), QStringLiteral("ask"));
    m_conflictCombo->addItem(tr("Automatically keep the newer version"),
                             QStringLiteral("newer"));
    form->addRow(tr("On conflict:"), m_conflictCombo);

    contentLayout->addLayout(form);

    auto* testRow = new QHBoxLayout();
    m_testButton = new QPushButton(tr("Test connection"), this);
    m_testStatus = new QLabel(this);
    m_testStatus->setWordWrap(true);
    testRow->addWidget(m_testButton);
    testRow->addWidget(m_testStatus, 1);
    contentLayout->addLayout(testRow);

    auto* hint = new QLabel(
        tr("Notes and PDFs are stored separately: notes under notes/, PDFs under pdfs/ "
           "in the configured folder."),
        this);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: gray;"));
    contentLayout->addWidget(hint);

    // SpeedyNote syncs the notebooks in its library wherever they are stored,
    // so showing the count tells the user immediately whether a sync can have
    // anything to upload.
    m_libraryLabel = new QLabel(this);
    m_libraryLabel->setWordWrap(true);
    m_libraryLabel->setStyleSheet(QStringLiteral("color: gray;"));
    contentLayout->addWidget(m_libraryLabel);

    contentLayout->addStretch();

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    mainLayout->addWidget(buttons);

    connect(m_testButton, &QPushButton::clicked, this, &WebDavSettingsDialog::testConnection);
    connect(m_showPasswordCheck, &QCheckBox::toggled, this, [this](bool checked) {
        m_passwordEdit->setEchoMode(checked ? QLineEdit::Normal : QLineEdit::Password);
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &WebDavSettingsDialog::onAccepted);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    loadSettings();
}

void WebDavSettingsDialog::done(int result)
{
#if defined(Q_OS_ANDROID) || defined(Q_OS_IOS)
    // BUG-A001, same as ControlPanelDialog: with a text field focused, closing
    // the dialog while the software keyboard is being reset can wedge or crash
    // the platform input delegate. Drop focus and the keyboard, then close on
    // the next turn of the event loop.
    static bool deferring = false;
    if (!deferring) {
        if (QWidget* focused = QApplication::focusWidget()) {
            focused->clearFocus();
        }
        if (QInputMethod* input = QGuiApplication::inputMethod()) {
            input->hide();
            input->commit();
        }
        deferring = true;
        QTimer::singleShot(150, this, [this, result]() {
            deferring = false;
            QDialog::done(result);
        });
        return;
    }
#endif
    QDialog::done(result);
}

void WebDavSettingsDialog::loadSettings()
{
    const WebDavSettings settings = WebDavSyncManager::instance()->settings();
    m_enabledCheck->setChecked(settings.enabled);
    m_urlEdit->setText(settings.url.toString());
    m_userEdit->setText(settings.username);
    m_passwordEdit->setText(settings.password);
    m_savePasswordCheck->setChecked(settings.savePassword);
    m_allowInsecureCheck->setChecked(settings.allowInsecure);
    m_intervalSpin->setValue(settings.intervalMinutes);
    m_startupCheck->setChecked(settings.syncOnStartup);
    m_afterChangesCheck->setChecked(settings.syncAfterChanges);
    const int conflictIndex =
        m_conflictCombo->findData(settings.conflictPolicy);
    m_conflictCombo->setCurrentIndex(conflictIndex >= 0 ? conflictIndex : 0);

    if (m_libraryLabel) {
        const int count = NotebookLibrary::instance()->recentNotebooks().size();
        if (count == 0) {
            m_libraryLabel->setText(
                tr("Your notebook library is empty, so a sync would have nothing "
                   "to upload. Open or create a notebook first."));
        } else {
            m_libraryLabel->setText(
                tr("Notebooks in your library: %1").arg(count));
        }
    }
}

WebDavSettings WebDavSettingsDialog::settingsFromUi() const
{
    WebDavSettings settings;
    settings.enabled = m_enabledCheck->isChecked();
    settings.url = QUrl(m_urlEdit->text().trimmed());
    settings.username = m_userEdit->text();
    settings.password = m_passwordEdit->text();
    settings.savePassword = m_savePasswordCheck->isChecked();
    settings.allowInsecure = m_allowInsecureCheck->isChecked();
    settings.intervalMinutes = m_intervalSpin->value();
    settings.syncOnStartup = m_startupCheck->isChecked();
    settings.syncAfterChanges = m_afterChangesCheck->isChecked();
    settings.conflictPolicy = m_conflictCombo->currentData().toString();
    return settings;
}

void WebDavSettingsDialog::onAccepted()
{
    const WebDavSettings settings = settingsFromUi();
    if (settings.enabled) {
        QString error;
        const QUrl baseUrl = WebDavClient::normaliseBaseUrl(settings.url, &error);
        if (!baseUrl.isValid()) {
            QMessageBox::warning(this, tr("WebDAV Sync"), error);
            return;
        }
        if (baseUrl.scheme() == QLatin1String("http") && !settings.allowInsecure) {
            QMessageBox::warning(
                this, tr("WebDAV Sync"),
                tr("This URL uses plain HTTP. Enable \"Allow HTTP and self-signed "
                   "certificates\" if you really want to sync without TLS."));
            return;
        }
    }
    WebDavSyncManager::instance()->saveSettings(settings);
    accept();
}

void WebDavSettingsDialog::testConnection()
{
    const WebDavSettings settings = settingsFromUi();
    QString error;
    const QUrl baseUrl = WebDavClient::normaliseBaseUrl(settings.url, &error);
    if (!baseUrl.isValid()) {
        m_testStatus->setText(error);
        return;
    }

    WebDavClient::Config config;
    config.baseUrl = baseUrl;
    config.username = settings.username;
    config.password = settings.password;
    config.allowInsecure = settings.allowInsecure;

    if (baseUrl.scheme() == QLatin1String("https") && !QSslSocket::supportsSsl()) {
        // Qt's TLS backend is missing (usual on Android without bundled
        // OpenSSL). Say so instead of leaving the user with a request that
        // never completes.
        m_testStatus->setText(
            tr("This build has no TLS support, so https:// servers cannot be "
               "reached. Use a build that bundles OpenSSL, or an http:// URL "
               "with the insecure option enabled."));
        return;
    }

    m_testButton->setEnabled(false);
    m_testStatus->setText(tr("Testing..."));

    auto* client = new WebDavClient(this);
    client->setConfig(config);
    client->list(QString(), false,
                 [this, client](bool ok, const QVector<Sync::WebDavEntry>&, const QString& error,
                                int) {
        if (!isVisible()) {
            client->deleteLater();
            return;
        }
        m_testButton->setEnabled(true);
        if (ok) {
            m_testStatus->setText(tr("Connection successful."));
        } else {
            m_testStatus->setText(tr("Connection failed: %1").arg(error));
        }
        client->deleteLater();
    });
}
