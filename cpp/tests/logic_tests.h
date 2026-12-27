#pragma once
#include <QStringList>
#include <QTest>

// Stands in for QTEST_MAIN in the test files that share one program (logic_tests.cpp).
bool add_logic_suite(const QMetaObject &suite, int (*run)(const QStringList &arguments));

#define LOGIC_SUITE(Suite)                                                                                                                    \
    [[maybe_unused]] static const bool added_to_logic_tests = add_logic_suite(Suite::staticMetaObject, [](const QStringList &arguments) { \
        Suite suite;                                                                                                                          \
        return QTest::qExec(&suite, arguments);                                                                                               \
    });
