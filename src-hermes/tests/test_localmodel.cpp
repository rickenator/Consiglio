// The local model installer: pinned identity, the systemd unit it writes, the
// hermes commands it runs, and the checksum gate that guards both downloads.
#include "localmodel.h"

#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class LocalModelTest : public QObject {
    Q_OBJECT
private slots:
    // An isolated data home, so "not installed" means it, on any machine.
    void initTestCase() {
        m_dir.reset(new QTemporaryDir);
        QVERIFY(m_dir->isValid());
        qputenv("XDG_DATA_HOME", m_dir->filePath("data").toUtf8());
        qputenv("XDG_CONFIG_HOME", m_dir->filePath("config").toUtf8());
        qunsetenv("CONSIGLIO_LLAMA_SERVER");
    }

    // The identity is pinned on purpose: a new upstream build is a deliberate
    // change with a new hash, not a silent drift.
    void identityIsPinned() {
        QCOMPARE(LocalModel::modelName(), QString("qwen2.5-0.5b-instruct"));
        QCOMPARE(LocalModel::serverTag(), QString("b12833"));
        QCOMPARE(LocalModel::modelSha256().size(), 64);
        QCOMPARE(LocalModel::serverSha256().size(), 64);
        QVERIFY(LocalModel::modelUrl().startsWith("https://huggingface.co/Qwen/Qwen2.5-0.5B-Instruct-GGUF/"));
        QVERIFY(LocalModel::serverUrl().contains("llama.cpp/releases/download/b12833/"));
        QVERIFY(LocalModel::baseUrl().startsWith("http://127.0.0.1:"));
        QCOMPARE(LocalModel::port(), 8791);
    }

    // Everything the service needs: loopback, our model, the model's own chat
    // template, and the libraries that ship beside llama-server.
    void unitFileIsExplicit() {
        const QString unit = LocalModel::unitFileContents();
        QVERIFY(unit.contains("Restart=on-failure"));
        QVERIFY(unit.contains("--host 127.0.0.1"));
        QVERIFY(unit.contains("--port 8791"));
        QVERIFY(unit.contains("--jinja"));
        // Hermes rejects windows below 64,000 tokens; the unit must clear it.
        QCOMPARE(LocalModel::contextLength(), 65536);
        QVERIFY(unit.contains("-c 65536"));
        QVERIFY(unit.contains("LD_LIBRARY_PATH="));
        QVERIFY(unit.contains(LocalModel::modelName()));
        QVERIFY(unit.contains("WantedBy=default.target"));
    }

    // What Hermes is told: an OpenAI-compatible endpoint, nothing else. No key.
    void hermesCommandsPointAtTheEndpoint() {
        const auto cmds = LocalModel::hermesConfigCommands();
        QCOMPARE(cmds.size(), 4);
        QCOMPARE(cmds.at(0), QStringList({"config", "set", "model.provider", "custom"}));
        QCOMPARE(cmds.at(1), QStringList({"config", "set", "model.base_url", LocalModel::baseUrl()}));
        QCOMPARE(cmds.at(2), QStringList({"config", "set", "model.default", LocalModel::modelName()}));
        QCOMPARE(cmds.at(3), QStringList({"config", "set", "model.context_length", "65536"}));
        for (const auto &c : cmds) {
            QVERIFY(!c.join(' ').contains("api_key", Qt::CaseInsensitive));
        }
    }

    void checksumGateAcceptsAndRejects() {
        QTemporaryDir dir;
        const QString file = dir.filePath("blob.bin");
        QFile f(file);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("consiglio");
        f.close();
        const QString good = QString::fromLatin1(
            QCryptographicHash::hash("consiglio", QCryptographicHash::Sha256).toHex());
        QVERIFY(LocalModel::sha256Matches(file, good));
        QVERIFY(LocalModel::sha256Matches(file, good.toUpper()));      // case-insensitive
        QVERIFY(!LocalModel::sha256Matches(file, QString(good).replace(0, 1, '0')));
        // An empty expectation only means "must exist" (used for local copies).
        QVERIFY(LocalModel::sha256Matches(file, QString()));
        QVERIFY(!LocalModel::sha256Matches(dir.filePath("missing"), QString()));
    }

    // The download plumbing without the network: curl over file://, then the
    // same verification path a real download takes.
    void downloadVerifiesWhatItWrote() {
        QTemporaryDir dir;
        const QString src = dir.filePath("src.bin");
        QFile f(src);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("payload");
        f.close();
        const QString dest = dir.filePath("out/dest.bin");
        const QString good = QString::fromLatin1(
            QCryptographicHash::hash("payload", QCryptographicHash::Sha256).toHex());

        QString error;
        QVERIFY(LocalModel::downloadTo(QStringLiteral("file://") + src, dest, good, &error));
        QVERIFY(QFileInfo::exists(dest));
        QVERIFY(!QFileInfo::exists(dest + ".part"));

        // A wrong expectation must delete the partial, not leave it behind.
        const QString bad = dir.filePath("out/bad.bin");
        QVERIFY(!LocalModel::downloadTo(QStringLiteral("file://") + src, bad,
                                        QString(64, 'a'), &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo::exists(bad));
        QVERIFY(!QFileInfo::exists(bad + ".part"));
    }

    void statusSaysWhatIsMissing() {
        const LocalModelStatus s = LocalModel::status();
        QVERIFY2(!s.serverKnown, qPrintable(s.serverPath));
        QVERIFY(!s.modelInstalled);
        QVERIFY(!s.detail.isEmpty());
        QVERIFY(s.detail.contains("llama.cpp") || s.detail.contains("model"));
    }

private:
    QScopedPointer<QTemporaryDir> m_dir;
};

QTEST_MAIN(LocalModelTest)
#include "test_localmodel.moc"
