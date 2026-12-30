// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE):
// the lock order of AuDesignerView::DesignerFinalize (designer/core/audesignerview.cpp:14620-14633,
// under the source's src/lib): LockSceneAtom, FindParentDesignerInEnv, LockDesignForRead, then
// UnlockDesign and UnlockSceneAtom.
//
// The game's locks must be released on every exit, or the next render or worker that takes them blocks
// for ever. Each unlock here runs from a destructor, so it also runs when the work in between throws.
// Templates over the binding, so the unit tests can drive them with a fake game.
#pragma once

#include "gamebinding.h"

#include <utility>

namespace gamelocks {

// Runs `unlock` when the scope ends, however it ends. An exception from `unlock` itself is swallowed:
// it can't be reported from a destructor, and letting it out while another is in flight ends the process.
template <class F>
class OnExit
{
public:
    explicit OnExit(F f) : m_f(std::move(f)) {}
    ~OnExit()
    {
        try {
            m_f();
        } catch (...) {
        }
    }
    OnExit(const OnExit&) = delete;
    OnExit& operator=(const OnExit&) = delete;

private:
    F m_f;
};

// LockSceneAtom ... UnlockSceneAtom around `fn(person)`. As in DesignerFinalize, the unlock runs whether
// or not there was an avatar (person is null then). The guard exists before the lock call, so a throw
// from inside the game's lock call (after it took the lock) still releases it.
template <class Binding, class Fn>
void withSceneLocked(const Binding& game, QWidget* view, Fn&& fn)
{
    game::DaPerson* person = nullptr;
    OnExit unlockScene([&] { game.unlockSceneAtom(view); });
    game.lockSceneAtom(view, &person);
    fn(person);
}

// The scene lock, then the studio's design read lock, around `fn(design, person)`. `fn` runs only if
// there is an avatar in a studio; `design` may be null. Both locks are released in reverse order.
template <class Binding, class Fn>
void withStudioDesignLocked(const Binding& game, QWidget* view, Fn&& fn)
{
    withSceneLocked(game, view, [&](game::DaPerson* person) {
        if (!person)
            return;
        game::DaDesigner* studio = game.parentDesigner(person);
        if (!studio)
            return;
        // As above: the guard first. Stock UnlockDesign runs whatever LockDesignForRead returned.
        OnExit unlockDesign([&] { game.unlockDesign(studio); });
        const game::AuDesign* design = game.lockDesignForRead(studio);
        fn(design, person);
    });
}

} // namespace gamelocks
