// 5250ng - A modern IBM TN5250 terminal emulator
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "screen_interface.h"
#include "script_ast.h"
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariant>
#include <functional>

class QRandomGenerator;

namespace core::scripting {

// Execution settings every script starts with. A script's own GLOBAL
// EXPECT_TIMEOUT / DELAY / JITTER commands override them for that run.
struct ExecutionDefaults {
    int expectTimeoutMs = 30000;  // EXPECT timeout
    int actionDelayMs = 0;        // fixed delay between actions
    int jitterMinMs = 0;          // random delay between actions, min..max
    int jitterMaxMs = 0;          // 0 disables jitter
};

class ScriptExecutor : public QObject {
    Q_OBJECT

  public:
    explicit ScriptExecutor(QObject *parent = nullptr);

    void setScreen(ScreenInterface *screen);

    void execute(const ParseResult &parseResult);
    void stop();
    bool isRunning() const { return m_running; }
    void setInitialVariables(const QHash<QString, QString> &vars);

    // Starting execution settings, applied at the start of every execute().
    // Negative values are treated as 0 and a jitter range given as
    // max < min is swapped.
    void setDefaults(const ExecutionDefaults &defaults);
    ExecutionDefaults defaults() const { return m_defaults; }

    // A random delay in [minMs, maxMs], drawn in 64 bits so the full int
    // range (for example GLOBAL JITTER 0 2147483647) cannot overflow.
    // A range given as max < min is swapped (defensive: the parser and
    // setDefaults() already order it).
    static int randomJitterMs(int minMs, int maxMs, QRandomGenerator *rng);

  signals:
    // Key injection — connect these to MainWindow lambdas that synthesize QKeyEvents
    void injectKeyPress(int key, Qt::KeyboardModifiers mods, const QString &text);
    void injectAIDKey(uint8_t aidByte);

    // Cursor movement
    void moveCursor(int row, int col);
    void moveCursorStep(const QString &direction); // UP/DOWN/LEFT/RIGHT
    void gotoInputField(int fieldIndex); // >0: 1-based index, -1: NEXT, -2: PREVIOUS

    // Status
    void executionStarted();
    // The timer delay before the next runnable step or terminal timeout.
    void delayScheduled(int milliseconds);
    void executionFinished();
    void executionError(int line, const QString &message);
    void logMessage(const QString &message);
    void pauseRequested();
    // masked[i] is true for INPUT PASSWORD prompts: the host should hide what
    // the user types in that field.
    void inputRequested(const QStringList &labels, const QStringList &varNames,
                        const QList<bool> &masked);

  public slots:
    void resumeAfterPause();
    void resumeAfterInput(const QStringList &varNames, const QStringList &values);
    void notifyScreenChanged();
    void notifyTerminalStateChanged();

  private slots:
    void executeStep();

  private:
    // Execution state
    bool m_running = false;
    ParseResult m_parseResult;
    int m_timeout = 30000;       // EXPECT timeout in ms
    int m_actionDelay = 0;       // Global fixed delay in ms (GLOBAL DELAY)
    int m_jitterMin = 0;         // Global random delay min in ms (GLOBAL JITTER)
    int m_jitterMax = 0;         // Global random delay max in ms (GLOBAL JITTER)
    ExecutionDefaults m_defaults;  // starting values for the four above

    // Function call stack
    struct CallFrame {
        QHash<QString, QString> savedVariables;  // pre-call values of parameters
        QSet<QString> savedSecrets;              // which of them were secret
        QVector<QString> paramNames;             // to know which to restore
        int execStackDepth;                      // m_execStack.size() at call time
    };
    QMap<QString, std::shared_ptr<ASTNode>> m_functions;
    QVector<CallFrame> m_callStack;
    void returnFromFunction();

    // Execution stack for nested blocks
    struct ExecFrame {
        QVector<std::shared_ptr<ASTNode>> *nodes;
        int index;
        int repeatCount;        // For REPEAT blocks
        int currentRepeat;
    };
    QVector<ExecFrame> m_execStack;
    void popExecFrame();

    // Variables
    QHash<QString, QString> m_variables;
    QHash<QString, QString> m_initialVariables;
    QString resolveVariable(const QString &name) const;
    bool resolveInteger(int &value, const QString &variable) const;
    void setVariable(const QString &name, const QString &value, bool secret = false);
    // usedSecret is set when the text references a secret variable.
    QString interpolateVariables(const QString &text, bool *usedSecret = nullptr) const;
    // For LOG and ABORT messages: secret variables are replaced by a mask.
    QString interpolateMessage(const QString &text) const;
    QString interpolate(const QString &text, bool maskSecrets, bool *usedSecret) const;

    // Variables holding INPUT PASSWORD values, or values derived from them
    QSet<QString> m_secretVariables;
    QSet<QString> m_pendingSecretInputs;  // masked INPUT targets awaiting resume

    // Current node execution
    QTimer m_stepTimer;
    void executeNode(const std::shared_ptr<ASTNode> &node);
    void scheduleNextStep(int delayMs = 0);
    bool keyboardLocked() const;
    bool keyboardLockedByInput(bool lockedBefore, int line);
    void injectText(const QString &text, int line);
    void waitForKeyboardUnlock(int line);
    bool dispatchTimeoutHandler();
    bool rejectInputIfErrorLocked(int line);
    void handleKeyboardError(int line);

    // EXPECT implementation
    void startExpect(const std::shared_ptr<ASTNode> &node);
    bool checkExpectCondition(const std::shared_ptr<ASTNode> &node) const;
    void endExpect(bool success);
    bool m_expectActive = false;
    std::shared_ptr<ASTNode> m_expectNode;
    QTimer m_expectTimer;

    // Condition evaluation
    bool evaluateCondition(const QString &left, CompareOp op, const QString &right, bool compareAsText) const;
    bool evaluateConditionNode(const ConditionNode &node) const;

    // GOTO support (only at root level)
    void gotoLabel(const QString &label);

    // Unwind the call stack and any nested exec frames so that the runtime
    // is back at top-level script context. Used when ON TIMEOUT / ON ERROR
    // handlers fire from inside a function: the handler label is, by
    // construction, top-level, so we must exit the function first.
    void unwindToTopLevel();

    // Error handlers
    QString m_onTimeoutLabel;
    QString m_onErrorLabel;

    // Explicit AID keys and auto-enter both wait for the host to unlock.
    bool m_waitingForUnlock = false;
    int m_keyboardWaitLine = 0;
    bool m_keyboardErrorHandled = false;
    QTimer m_keyboardUnlockTimer;
    // Rest of a TYPE statement held back while an auto-enter it triggered
    // waits for the host
    QString m_pendingText;

    // Screen interface reference (implemented by host application)
    ScreenInterface *m_screen = nullptr;

    // Built-in variable updates
    void updateBuiltinVariables();

    // Screen text helpers
    int boundedCursorSteps(int count, bool wraps) const;
    QString readScreenText(int row, int col, int length) const;
    QString readFieldText(int row, int col) const;
    bool screenContainsText(const QString &text) const;
    bool screenContainsTextAt(const QString &text, int row, int col) const;
    bool screenContainsTextAtRow(const QString &text, int row) const;
};

} // namespace core::scripting
