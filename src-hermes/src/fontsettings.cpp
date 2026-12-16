#include "fontsettings.h"

#include "confighistory.h"

#include <QSettings>

namespace {
constexpr int kChatDefault = 16;
constexpr int kThinkingDefault = 15;
constexpr int kToolDefault = 13;
} // namespace

FontSettings::FontSettings(QObject *parent) : QObject(parent) {
    QSettings s;
    m_chat = s.value("fonts/chat", kChatDefault).toInt();
    m_thinking = s.value("fonts/thinking", kThinkingDefault).toInt();
    m_tool = s.value("fonts/tool", kToolDefault).toInt();
}

int FontSettings::chatPx() const { return m_chat; }
int FontSettings::thinkingPx() const { return m_thinking; }
int FontSettings::toolPx() const { return m_tool; }

void FontSettings::setChatPx(int px) {
    if (px < 8 || px > 72) return;
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return;
    m_chat = px;
    QSettings s;
    s.setValue("fonts/chat", px);
    s.sync();
    ConfigHistory::instance().settingsChanged(
        QStringLiteral("Consiglio settings: fonts/chat -> %1").arg(px));
    emit changed();
}

void FontSettings::setThinkingPx(int px) {
    if (px < 8 || px > 72) return;
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return;
    m_thinking = px;
    QSettings s;
    s.setValue("fonts/thinking", px);
    s.sync();
    ConfigHistory::instance().settingsChanged(
        QStringLiteral("Consiglio settings: fonts/thinking -> %1").arg(px));
    emit changed();
}

void FontSettings::setToolPx(int px) {
    if (px < 8 || px > 72) return;
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return;
    m_tool = px;
    QSettings s;
    s.setValue("fonts/tool", px);
    s.sync();
    ConfigHistory::instance().settingsChanged(
        QStringLiteral("Consiglio settings: fonts/tool -> %1").arg(px));
    emit changed();
}

void FontSettings::resetToDefaults() {
    QString error;
    if (!ConfigHistory::instance().settingsAboutToChange(&error)) return;
    m_chat = kChatDefault;
    m_thinking = kThinkingDefault;
    m_tool = kToolDefault;
    QSettings s;
    s.setValue("fonts/chat", m_chat);
    s.setValue("fonts/thinking", m_thinking);
    s.setValue("fonts/tool", m_tool);
    s.sync();
    ConfigHistory::instance().settingsChanged(QStringLiteral("Consiglio settings: fonts reset to defaults"));
}
