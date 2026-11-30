# pzbridge: local JSON-RPC server that lets tools drive the editors live.
QT += network widgets
INCLUDEPATH += $$PWD
DEPENDPATH += $$PWD
HEADERS += $$PWD/pzbridgeserver.h $$PWD/pzbridgedock.h
SOURCES += $$PWD/pzbridgeserver.cpp $$PWD/pzbridgedock.cpp
