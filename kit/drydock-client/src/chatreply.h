// SPDX-License-Identifier: MIT
// The server's in-game answer to a save to storage media, picked out of the client's chat traffic.
//
// The server answers a media save only with a thought (AuAtomInterface::DesignerGearSaveSc,
// atom/core/auatominterface.cpp:7244-7303 under the game source's src/lib, sent by g_Au.SendAtomChat).
// The client's chat thread emits each decrypted chat packet as DtClientChat::ChatReceived(QByteArray)
// (client/communications/dtclientchat.cpp:288-299), a QDataStream with the packet's strings in it. The
// hook looks in those packets only for the result sentences of that one function; any other chat is
// ignored and nothing of it is kept.
#pragma once

#include <QByteArray>
#include <QString>

struct MediaReply
{
    QString text;    // the whole sentence, as the game shows it
    QString outcome; // saved, mediaDefective, noFreeSpace, alreadyStored, sameNameAndArchitect, mediaError, noMedia
};

// True if `blob` holds one of the media-save result sentences (English client), with the sentence and
// its outcome in *out.
bool findMediaSaveReply(const QByteArray& blob, MediaReply* out);

#include <QObject>

// Listens to chat packets (connected by signal name, queued from the chat thread) and keeps the first
// media-save reply among them. Nothing else from the packets is kept.
class MediaReplyWatch : public QObject
{
    Q_OBJECT
public:
    // Connects `sender`'s `signature` (e.g. "ChatReceived(QByteArray)") to received(). False if it has none.
    bool watch(QObject* sender, const char* signature);
    bool replied() const { return m_replied; }
    MediaReply reply() const { return m_reply; }

public slots:
    void received(const QByteArray& blob);

private:
    bool m_replied = false;
    MediaReply m_reply;
};
