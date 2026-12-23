#pragma once

#include <QtWidgets/QDialog>

#include "minecraft/auth/AuthFlow.h"
#include "minecraft/auth/MinecraftAccount.h"

namespace Ui {
class AuthlibInjectorLoginDialog;
}

class AuthlibInjectorLoginDialog : public QDialog {
    Q_OBJECT

   public:
    ~AuthlibInjectorLoginDialog();
    static MinecraftAccountPtr newAccount(QWidget* parent);
    // Same dialog with the auth server fixed to Ely.by, so the user only
    // enters their Ely.by username/email and password.
    static MinecraftAccountPtr newElyAccount(QWidget* parent);
    int exec() override;

   private:
    explicit AuthlibInjectorLoginDialog(QWidget* parent = 0, const QString& presetServerUrl = {});

   protected slots:
    void onTaskFailed(QString reason);
    void onAuthFlowStatus(QString status);

   private:
    Ui::AuthlibInjectorLoginDialog* ui;
    MinecraftAccountPtr m_account;
    shared_qobject_ptr<AuthFlow> m_authflow_task;
};
