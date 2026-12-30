// SPDX-License-Identifier: MIT
// Runs the tests of every *_tests.cpp. An argument: only those whose name holds it. No game runs: the client's files are read as files.
#include "check.h"

#include <QGuiApplication>

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    return check::run(argc > 1 ? argv[1] : nullptr) != 0;
}
