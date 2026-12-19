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

#include <5250script/screen_interface.h>
#include <5250script/script_executor.h>
#include <5250script/script_parser.h>
#include <QSignalSpy>
#include <QtTest/QtTest>

using namespace core::scripting;

// Minimal ScreenInterface stub for executor tests.
class FakeScreen : public ScreenInterface {
  public:
    int rows() const override { return m_rows; }
    int cols() const override { return m_cols; }
    int cursorRow() const override { return 0; }
    int cursorCol() const override { return 0; }
    QString readText(int, int, int length) const override { return QString(length, ' '); }
    QString readFieldText(int, int) const override { return {}; }
    KeyboardState keyboardState() const override { return m_state; }
    bool messageWaiting() const override { return false; }

    void setKeyboardState(KeyboardState s) { m_state = s; }

  private:
    int m_rows = 24;
    int m_cols = 80;
    KeyboardState m_state = KeyboardState::Unlocked;
};

class TestScriptExecutor : public QObject {
    Q_OBJECT

  private slots:
    void rejectsCursorPositionOutsideScreen();
    void comparesDecimalsAndAccumulatesWideIntegers();
    void rejectsIntegerOverflow();
    void onTimeoutFromInsideFunction();
    void quotedNumericTextComparesLexicographically();
    void resolvesNumericVariablesAndParenthesizedExpect();
    void parenthesizedExpectRejectsInvalidColumn();
    void aidTimeoutJumpsToHandler();
    void normalAidRejectsHostLockedKeyboard();
    void systemRequestDoesNotWaitForUnlock();
    void attentionWaitsIfHostAdapterLocksKeyboard();
    void attentionHandlesSynchronousKeyboardError();
    void argumentsUseCallerVariables();
    void emptyWhileWaitsForConditionToChange();
    void nestedRepeatRestoresOuterIndex();
    void stoppingCancelsPendingStep();
};

void TestScriptExecutor::argumentsUseCallerVariables() {
    ScriptExecutor executor;
    ScriptParser parser;
    const auto parsed = parser.parse(
        "DEF swap($a, $b)\n"
        "  LOG \"$a $b\"\n"
        "ENDDEF\n"
        "SET $a 1\n"
        "SET $b 2\n"
        "CALL swap($b, $a)\n"
        "LOG \"$a $b\"\n");
    QVERIFY(!parsed.hasErrors());

    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 2);
    QCOMPARE(logged[0].first().toString(), "2 1");
    QCOMPARE(logged[1].first().toString(), "1 2");
}

void TestScriptExecutor::emptyWhileWaitsForConditionToChange() {
    FakeScreen screen;
    screen.setKeyboardState(ScreenInterface::KeyboardState::Locked);
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    const auto parsed = parser.parse(
        "GLOBAL DELAY 10\n"
        "WHILE $KEYBOARD_STATE == \"LOCKED\"\n"
        "ENDWHILE\n"
        "LOG \"unlocked\"\n");
    QVERIFY(!parsed.hasErrors());

    QSignalSpy delayed(&executor, &ScriptExecutor::delayScheduled);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QTRY_VERIFY(delayed.size() >= 5 || !finished.isEmpty());
    QVERIFY(logged.isEmpty());
    QVERIFY(executor.isRunning());
    screen.setKeyboardState(ScreenInterface::KeyboardState::Unlocked);
    executor.notifyTerminalStateChanged();
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "unlocked");
}

void TestScriptExecutor::nestedRepeatRestoresOuterIndex() {
    ScriptExecutor executor;
    ScriptParser parser;
    const auto parsed = parser.parse(
        "DEF nested()\n"
        "  REPEAT 3\n"
        "    RETURN\n"
        "  ENDREPEAT\n"
        "ENDDEF\n"
        "REPEAT 2\n"
        "  REPEAT 3\n"
        "    LOG \"inner=$REPEAT_INDEX\"\n"
        "  ENDREPEAT\n"
        "  LOG \"outer=$REPEAT_INDEX\"\n"
        "  CALL nested()\n"
        "  LOG \"returned=$REPEAT_INDEX\"\n"
        "ENDREPEAT\n");
    QVERIFY(!parsed.hasErrors());

    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QStringList messages;
    for (const auto &entry : logged)
        messages.append(entry.first().toString());
    QCOMPARE(messages, (QStringList{"inner=0", "inner=1", "inner=2", "outer=0", "returned=0",
                                   "inner=0", "inner=1", "inner=2", "outer=1", "returned=1"}));
}

// Regression test for #3: ON TIMEOUT must fire even when the EXPECT that
// times out was entered from within a CALL-ed function. Previously the
// handler was suppressed because gotoLabel() refused to run with a non-empty
// call stack, terminating the script with "GOTO is not allowed inside
// functions" instead of dispatching to the user-registered handler.
void TestScriptExecutor::onTimeoutFromInsideFunction() {
    FakeScreen screen;
    ScriptExecutor executor;
    executor.setScreen(&screen);

    const QString source =
        "GLOBAL EXPECT_TIMEOUT 50\n"
        "ON TIMEOUT GOTO handler\n"
        "CALL f()\n"
        "LOG \"should-not-run\"\n"
        "LABEL handler\n"
        "LOG \"caught\"\n"
        "\n"
        "DEF f()\n"
        "    EXPECT TEXT \"never-present\"\n"
        "ENDDEF\n";

    ScriptParser parser;
    auto result = parser.parse(source);
    QVERIFY(!result.hasErrors());

    QSignalSpy logSpy(&executor, &ScriptExecutor::logMessage);
    QSignalSpy errorSpy(&executor, &ScriptExecutor::executionError);
    QSignalSpy finishedSpy(&executor, &ScriptExecutor::executionFinished);

    executor.execute(result);

    QVERIFY(finishedSpy.wait(5000));

    // The handler must have run — LOG "caught" should appear.
    bool caughtLogged = false;
    bool shouldNotRunLogged = false;
    for (const auto &args : logSpy) {
        const QString msg = args.at(0).toString();
        if (msg == "caught") caughtLogged = true;
        if (msg == "should-not-run") shouldNotRunLogged = true;
    }
    QVERIFY(caughtLogged);
    QVERIFY(!shouldNotRunLogged);

    // No "GOTO is not allowed inside functions" error should be emitted.
    for (const auto &args : errorSpy) {
        const QString msg = args.at(1).toString();
        QVERIFY2(!msg.contains("GOTO is not allowed inside functions"),
                 qPrintable(QString("unexpected error: %1").arg(msg)));
    }
}

void TestScriptExecutor::stoppingCancelsPendingStep() {
    ScriptExecutor executor;
    ScriptParser parser;
    QSignalSpy delayed(&executor, &ScriptExecutor::delayScheduled);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);

    connect(&executor, &ScriptExecutor::delayScheduled, &executor, [&](int ms) {
        if (ms == 100)
            executor.stop();
    });
    executor.execute(parser.parse("WAIT 100"));
    QTRY_VERIFY(!executor.isRunning());

    executor.execute(parser.parse("WAIT 60000\nLOG \"too early\""));
    QTRY_COMPARE(delayed.last().first().toInt(), 60000);
    QTest::qWait(250);
    QVERIFY(logged.isEmpty());
    QVERIFY(executor.isRunning());
    executor.stop();
}

void TestScriptExecutor::aidTimeoutJumpsToHandler() {
    ScriptExecutor executor;
    ScriptParser parser;
    const auto parsed = parser.parse(
        "GLOBAL EXPECT_TIMEOUT 20\nON TIMEOUT GOTO handler\n"
        "PRESS ENTER\nABORT \"unexpected\"\n"
        "LABEL handler\nLOG \"$EXPECT_RESULT\"\n");
    QVERIFY(!parsed.hasErrors());
    QSignalSpy aids(&executor, &ScriptExecutor::injectAIDKey);
    QSignalSpy errors(&executor, &ScriptExecutor::executionError);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(aids.size(), 1);
    QVERIFY(errors.isEmpty());
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "TIMEOUT");
}

void TestScriptExecutor::normalAidRejectsHostLockedKeyboard() {
    FakeScreen screen;
    screen.setKeyboardState(ScreenInterface::KeyboardState::Locked);
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    QSignalSpy aids(&executor, &ScriptExecutor::injectAIDKey);
    QSignalSpy errors(&executor, &ScriptExecutor::executionError);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parser.parse("PRESS ENTER"));
    QVERIFY(finished.wait(1000));
    QVERIFY(aids.isEmpty());
    QCOMPARE(errors.size(), 1);
    QVERIFY(errors.first().at(1).toString().contains("locked by the host"));
}

void TestScriptExecutor::systemRequestDoesNotWaitForUnlock() {
    FakeScreen screen;
    screen.setKeyboardState(ScreenInterface::KeyboardState::Locked);
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    QSignalSpy aids(&executor, &ScriptExecutor::injectAIDKey);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parser.parse("PRESS SYSREQ\nLOG continued"));
    QVERIFY(finished.wait(1000));
    QCOMPARE(aids.size(), 1);
    QCOMPARE(aids.first().first().toUInt(), 0x71u);
    QCOMPARE(logged.size(), 1);
}

void TestScriptExecutor::attentionWaitsIfHostAdapterLocksKeyboard() {
    FakeScreen screen;
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    connect(&executor, &ScriptExecutor::injectAIDKey, &executor, [&](uint8_t aid) {
        QCOMPARE(aid, uint8_t(0x70));
        screen.setKeyboardState(ScreenInterface::KeyboardState::Locked);
        executor.notifyTerminalStateChanged();
    });
    QSignalSpy delays(&executor, &ScriptExecutor::delayScheduled);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parser.parse("PRESS ATTN\nLOG continued"));
    QTRY_COMPARE(delays.last().first().toInt(), 30000);
    QVERIFY(logged.isEmpty());
    screen.setKeyboardState(ScreenInterface::KeyboardState::Unlocked);
    executor.notifyTerminalStateChanged();
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
}

void TestScriptExecutor::attentionHandlesSynchronousKeyboardError() {
    FakeScreen screen;
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    connect(&executor, &ScriptExecutor::injectAIDKey, &executor, [&](uint8_t) {
        screen.setKeyboardState(ScreenInterface::KeyboardState::ErrorLocked);
        executor.notifyTerminalStateChanged();
    });
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    const auto parsed = parser.parse(
        "ON ERROR GOTO handler\nPRESS ATTN\nLOG skipped\nLABEL handler\nLOG handled");
    QVERIFY(!parsed.hasErrors());
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "handled");
}

void TestScriptExecutor::quotedNumericTextComparesLexicographically() {
    ScriptExecutor executor;
    ScriptParser parser;
    const auto parsed = parser.parse(
        "IF \"001\" != \"1\" AND \"10\" < \"2\" AND 001 == 1\n"
        "  LOG passed\n"
        "ENDIF\n");
    QVERIFY(!parsed.hasErrors());
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "passed");
}

void TestScriptExecutor::comparesDecimalsAndAccumulatesWideIntegers() {
    ScriptExecutor executor;
    ScriptParser parser;
    const auto parsed = parser.parse(
        "SET $n 2147483647\nINC $n\nADD $n 3000000000\nDEC $n\n"
        "IF $n == 5147483647 AND \"9.5\" < 10 AND \"9223372036854775807.5\" > 9223372036854775807\n"
        "  LOG passed\n"
        "ENDIF\n");
    QVERIFY(!parsed.hasErrors());
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "passed");
}

void TestScriptExecutor::rejectsIntegerOverflow() {
    for (const QString &source : {QStringLiteral("SET $n 9223372036854775807\nINC $n"),
                                  QStringLiteral("SET $n -9223372036854775808\nDEC $n")}) {
        ScriptExecutor executor;
        ScriptParser parser;
        const auto parsed = parser.parse(source);
        QVERIFY(!parsed.hasErrors());
        QSignalSpy errors(&executor, &ScriptExecutor::executionError);
        QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
        executor.execute(parsed);
        QVERIFY(finished.wait(1000));
        QCOMPARE(errors.size(), 1);
        QCOMPARE(errors.first().first().toInt(), 2);
    }
}

void TestScriptExecutor::rejectsCursorPositionOutsideScreen() {
    for (const QString &source : {QStringLiteral("MOVE CURSOR AT (0,0)"),
                                  QStringLiteral("MOVE CURSOR AT (99,999)")}) {
        FakeScreen screen;
        ScriptExecutor executor;
        executor.setScreen(&screen);
        ScriptParser parser;
        const auto parsed = parser.parse(source);
        QVERIFY(!parsed.hasErrors());
        QSignalSpy cursor(&executor, &ScriptExecutor::moveCursor);
        QSignalSpy errors(&executor, &ScriptExecutor::executionError);
        QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
        executor.execute(parsed);
        QVERIFY(finished.wait(1000));
        QVERIFY(cursor.isEmpty());
        QCOMPARE(errors.size(), 1);
    }
}

void TestScriptExecutor::resolvesNumericVariablesAndParenthesizedExpect() {
    FakeScreen screen;
    ScriptExecutor executor;
    executor.setScreen(&screen);
    executor.setInitialVariables({{"$SESSION_PASSWORD", "2"}});
    ScriptParser parser;
    const auto parsed = parser.parse(
        "SET $n 2\nSET $total 1\n"
        "REPEAT $n\nINC $total\nENDREPEAT\n"
        "ADD $total $SESSION_PASSWORD\n"
        "EXTRACT $text FROM $n 1 LENGTH $n\n"
        "EXTRACT $line LINE $n\n"
        "EXPECT CURSOR AT (1,1)\nLOG \"$EXPECT_RESULT\"\n"
        "EXPECT TEXT \"  \" AT (1,1)\nLOG \"$EXPECT_RESULT\"\n"
        "IF $total == 5 AND $text == \"  \" AND $line CONTAINS \"  \" AND 9.5 < 10\n"
        "  TYPE $total\n"
        "  LOG \"$total\"\n"
        "ENDIF\n");
    QVERIFY(!parsed.hasErrors());

    QSignalSpy keys(&executor, &ScriptExecutor::injectKeyPress);
    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(keys.size(), 1);
    QCOMPARE(keys.first().at(2).toString(), "5");
    QCOMPARE(logged.size(), 3);
    QCOMPARE(logged[0].first().toString(), "OK");
    QCOMPARE(logged[1].first().toString(), "OK");
    QCOMPARE(logged[2].first().toString(), "********");
}

void TestScriptExecutor::parenthesizedExpectRejectsInvalidColumn() {
    FakeScreen screen;
    ScriptExecutor executor;
    executor.setScreen(&screen);
    ScriptParser parser;
    const auto parsed = parser.parse(
        "GLOBAL EXPECT_TIMEOUT 0\nEXPECT TEXT \"\" AT (1,81)\nLOG \"$EXPECT_RESULT\"");
    QVERIFY(!parsed.hasErrors());

    QSignalSpy logged(&executor, &ScriptExecutor::logMessage);
    QSignalSpy finished(&executor, &ScriptExecutor::executionFinished);
    executor.execute(parsed);
    QVERIFY(finished.wait(1000));
    QCOMPARE(logged.size(), 1);
    QCOMPARE(logged.first().first().toString(), "TIMEOUT");
}

QTEST_MAIN(TestScriptExecutor)
#include "test_script_executor.moc"
