// SPDX-License-Identifier: MIT
// The hook as a Qt "generic" plugin. Qt loads it when the client is started with QT_PLUGIN_PATH=<the folder with
// generic/drydockmods.dll> and QT_QPA_GENERIC_PLUGINS=drydockmods; nothing is written into the client's folder.
#pragma once

#include <QGenericPlugin>

class DrydockModsPlugin : public QGenericPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QGenericPluginFactoryInterface_iid FILE "drydockmods.json")
public:
    QObject* create(const QString& key, const QString& specification) override;
};
