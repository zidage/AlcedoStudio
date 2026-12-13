//  Copyright 2026 Yurun Zi
//  SPDX-License-Identifier: Apache-2.0

#include <QCoreApplication>
#include <QThread>

int main(int argc, char** argv) {
  QCoreApplication application(argc, argv);
  QThread::sleep(3);
  return 0;
}
