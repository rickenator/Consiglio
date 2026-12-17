#pragma once

#include <QObject>
#include <QSettings>

// Per-balloon font sizes for the chat pane, persisted across launches.
// Three independent controls:
//   chat     — agent answer text + user bubbles
//   thinking — reasoning stream
//   tool     — tool-call title + output
class FontSettings : public QObject {
    Q_OBJECT
public:
    explicit FontSettings(QObject *parent = nullptr);

    int chatPx() const;
    int thinkingPx() const;
    int toolPx() const;

    // Apply a size and persist it. Emits changed() so the pane can restyle.
    // Returns false (leaving the current size and settings untouched) when the
    // config-history backup blocks the write or the value is out of range.
    bool setChatPx(int px);
    bool setThinkingPx(int px);
    bool setToolPx(int px);

    // Restore the defaults (16 / 15 / 13). Returns false when blocked.
    bool resetToDefaults();

    // Update the live sizes without persisting or recording config history.
    // Used for Settings live previews and by the dialog's batch Save.
    void applyValues(int chat, int thinking, int tool);

signals:
    void changed();

private:
    int m_chat;
    int m_thinking;
    int m_tool;
};
