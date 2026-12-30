// SPDX-License-Identifier: MIT
// The library requests' refusals that name where they work, and the words for a list that hasn't come.
//
// "In a studio" is AuDesignerView::IsInDesignEnvironment (designer/core/audesignerview.cpp:15807-15810 under
// the game source's src/lib), the view's design mode, which the client takes from the DaDesigner the
// avatar is in (5199-5213). A Design Studio building's console and a ship's designer terminal both put
// the avatar in a DaDesigner (atom/core/auatominterface.cpp:2757; atom/entities/actors/daperson.cpp:15335-15360),
// and the server sets the same studio mode for both (DtChatChannel::EnteredDesigner,
// app/servers/scene/dtchatchannel.cpp:8279-8296). So the hook's check accepts either.
#pragma once

#include <QString>

namespace libraryText {

inline QString studioOnlyMedia()
{
    return QStringLiteral(
        "Writing a blueprint to storage media is done from a Design Studio or a ship's designer terminal: the game's "
        "own menu only offers it there, and the public server source ignores the request anywhere else "
        "(app/servers/scene/dtchatchannel.cpp:3329). Nothing was sent. To see what the live server does, send it "
        "anyway with media-save --outside-studio.");
}

inline QString studioOnlyOpen()
{
    return QStringLiteral(
        "Opening a library design works only in a Design Studio or a ship's designer terminal: the server loads it "
        "into the studio you are in and ignores the request anywhere else (dtchatchannel.cpp:6250 in the game "
        "source). The game never sends a whole library design anywhere but into a studio. Nothing was sent.");
}

// After the one request of an action, no list came in time. The hook sends nothing more in this action.
// `oneMore`: this was the session's first automatic request, so the next action that needs the list may ask
// once more by itself (libraryrefresh.h).
//
// The request is the stock button's own: AuDesignLibOpenDlg::RequestDesigns and AuDesignerGearSave::RequestDesigns
// are, in the shipped 2.0.7 exe, a bare tail call to AuApp::ScLibraryRequestDesigns on QCoreApplication::self, the
// function and object the hook calls (designer/core/audesignlibopendlg.cpp:215-217). What differs is the server's
// state. DtChatChannel::DesignerArchitectListSc (app/servers/scene/dtchatchannel.cpp:7965-7976) answers the first
// list request on a connection with only the thought below and starts loading the designs; it sends the list from
// the next request on. Entering a Design Studio (EnteredDesigner, 8280-8302) starts that load and sets the same
// flag without the thought, so in a studio the first request already gets the list. That is why the button
// normally "just works": it lives in studio windows. Outside a studio, on a fresh connection, one request can
// only start the load, whoever sends it.
inline QString listNotArrived(int seconds, bool inStudio, bool oneMore)
{
    const QString head = QStringLiteral(
        "No library list came within %1 s of the hook's request, and nothing more was sent. This says nothing "
        "about what is in your library. ").arg(seconds);
    const QString why = QStringLiteral(
        "It was the same request the game's Refresh Blueprints button sends. Outside a Design Studio, the server "
        "answers the first one after you connect with only the thought \"A librarian is retrieving my spacecraft "
        "designs\" and no list; that starts the loading, and it sends the list from the next request on "
        "(app/servers/scene/dtchatchannel.cpp:7965-7976 in the game source). Entering a Design Studio starts that "
        "load without the thought, which is why the button there usually fills the list straight away. ");
    if (oneMore) {
        const QString next = QStringLiteral(
            "The hook asks once more by itself on your next library command, if the list is still empty then. "
            "Pressing Refresh Blueprints in the game works too, and --refresh asks again at any time.");
        if (inStudio)
            return head + QStringLiteral("The library may still be loading; run the same command again. ") + next;
        return head + QStringLiteral("Most likely the server has started loading your library; run the same "
                                     "command again to fetch it. ") + why + next;
    }
    const QString none = QStringLiteral(
        "The hook has used its automatic requests for this session and sends nothing more by itself. ");
    if (inStudio)
        return head + QStringLiteral("The library may still be loading. ") + none +
               QStringLiteral("Press Refresh Blueprints in the game, or run the hook again with --refresh.");
    return head + why + none +
           QStringLiteral("Ask once more now: run library --refresh, or press Refresh Blueprints in the game.");
}

// The client's list is empty and the session's automatic requests are spent (or a --refresh spent them).
inline QString listEmptyNothingSent()
{
    return QStringLiteral(
        "The client's library list is empty. The hook asks the server by itself at most twice a session, and "
        "only while the list is empty; it has used its automatic requests, or you asked with --refresh first, "
        "so this time it sent nothing. This says nothing about what is in your library. If the hook's requests came outside a Design Studio right after you connected, the server "
        "only started loading your designs then. Press Refresh Blueprints in the game, or add --refresh when you "
        "run the hook again.");
}

inline QString leftStudio()
{
    return QStringLiteral("You are no longer in a Design Studio or a ship's designer terminal.");
}

} // namespace libraryText
