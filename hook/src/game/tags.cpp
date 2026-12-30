// SPDX-License-Identifier: MIT
#include "tags.h"

#include "../mods/display_packs.h"
#include "osm.h"

#include <QStringList>

#include <algorithm>

namespace ship {

namespace {

bool isDigit(QChar c) { return c >= QLatin1Char('0') && c <= QLatin1Char('9'); }
bool isSmall(QChar c) { return c >= QLatin1Char('a') && c <= QLatin1Char('z'); }
bool isHex(QChar c) { return isDigit(c) || (c >= QLatin1Char('a') && c <= QLatin1Char('f')) || (c >= QLatin1Char('A') && c <= QLatin1Char('F')); }

template <class Is> bool all(const QString& s, Is is)
{
    return !s.isEmpty() && std::all_of(s.cbegin(), s.cend(), is);
}

int startOf(const QString& group, int from = 0)
{
    const auto is = [](QChar c, char small) { return (c.unicode() | 0x20) == small; };
    const QChar* c = group.constData();
    for (int i = from; i + 4 <= group.size(); ++i)
        if (c[i] == QLatin1Char('#') && is(c[i + 1], 'o') && is(c[i + 2], 's') && (is(c[i + 3], 'd') || is(c[i + 3], 'm')))
            return i;
    return -1;
}

int endOfToken(const QString& group, int start)
{
    int end = start + 4;
    while (end < group.size()) {
        const bool isPair = group.at(end).isHighSurrogate() && end + 1 < group.size() && group.at(end + 1).isLowSurrogate();
        const uint letter = isPair ? QChar::surrogateToUcs4(group.at(end), group.at(end + 1)) : group.at(end).unicode();
        if (!QChar::isLetterOrNumber(letter) && letter != '-' && letter != '_')
            break;
        end += isPair ? 2 : 1;
    }
    return end;
}

bool isReservedFamily(const QString& token)
{
    return token == QLatin1String("#osm1-anim") || token.startsWith(QLatin1String("#osm1-anim-")) ||
           token == QLatin1String("#osm1-light") || token.startsWith(QLatin1String("#osm1-light-")) ||
           token == QLatin1String("#osm1-model") || token.startsWith(QLatin1String("#osm1-model-")) ||
           token == QLatin1String("#osm1-x") || token.startsWith(QLatin1String("#osm1-x-"));
}

bool isValidTrigger(const QString& t)
{
    return t == QLatin1String("always") || t == QLatin1String("pwr") || t == QLatin1String("ftl") ||
           t == QLatin1String("alert") || t == QLatin1String("gear") || t == QLatin1String("seat") ||
           t == QLatin1String("dmg");
}

bool isValidBehavior(const QString& b)
{
    return b == QLatin1String("on") || b == QLatin1String("pulse") || b == QLatin1String("flicker") ||
           b == QLatin1String("alert") || b == QLatin1String("pwr") || b == QLatin1String("ftl") ||
           b == QLatin1String("dmg");
}

bool readDisplay(const QString& rest, bool ofPack, bool allowV2, Tag* tag)
{
    const QStringList words = rest.split(QLatin1Char('-'));
    int at = 0;
    if (ofPack) {
        const QString& pack = words[at];
        if (pack.size() < 2 || pack.size() > 40 || !isSmall(pack[0]) ||
            !all(pack, [](QChar c) { return isSmall(c) || isDigit(c); }))
            return false;
        tag->pack = words[at++];
        if (tag->pack == QLatin1String("anim") || tag->pack == QLatin1String("light") ||
            tag->pack == QLatin1String("model") || tag->pack == QLatin1String("x") ||
            tag->pack == QLatin1String("sys"))
            return false;
    }
    if (at >= words.size())
        return false;
    if (ofPack) {
        const QString& kw = words[at];
        if (kw.isEmpty() || kw.size() > 32 || !isSmall(kw[0]) ||
            !all(kw, [](QChar c) { return isSmall(c) || isDigit(c) || c == QLatin1Char('_'); }))
            return false;
    } else if (!all(words[at], isSmall)) {
        return false;
    }
    tag->kind = words[at++];
    if (at < words.size()) {
        QString look = words[at];
        const bool high = look.endsWith(QLatin1Char('h'));
        if (high)
            look.chop(1);
        if (look.size() <= 2 && all(look, isDigit)) {
            tag->look = look.toInt();
            tag->high = high;
            ++at;
        }
    }
    if (at < words.size() && words[at].startsWith(QLatin1Char('z'))) {
        const QString size = words[at].mid(1);
        if (size.size() < 2 || size.size() > 3 || !all(size, isDigit) || size.toInt() < 10)
            return false;
        tag->scale100 = size.toInt();
        ++at;
    }
    if (allowV2 && at < words.size() && words[at].startsWith(QLatin1Char('f'))) {
        const QString raise = words[at].mid(1);
        if (raise.size() < 2 || raise.size() > 3 || !all(raise, isDigit))
            return false;
        const int val = raise.toInt();
        if (val < 1 || val > 999)
            return false;
        tag->raise10 = val;
        ++at;
    }
    if (allowV2 && at < words.size() && words[at] == QLatin1String("holo")) {
        tag->holo = true;
        ++at;
    }
    if (at < words.size() && words[at] == QLatin1String("up")) {
        tag->up = true;
        ++at;
    }
    return at == words.size();
}

std::optional<AnimTag> parseAnimToken(const QString& rest)
{
    const QStringList parts = rest.split(QLatin1Char('-'));
    if (parts.isEmpty())
        return std::nullopt;
    AnimTag a;
    a.motion = parts[0];
    if (a.motion != QLatin1String("spin") && a.motion != QLatin1String("slide") &&
        a.motion != QLatin1String("hinge") && a.motion != QLatin1String("bob") &&
        a.motion != QLatin1String("pulse"))
        return std::nullopt;
    a.axis = QStringLiteral("z");
    a.speed10 = 10;
    a.range10 = 10;
    a.trigger = QStringLiteral("always");
    a.pivot = QStringLiteral("c");

    for (int i = 1; i < parts.size(); ++i) {
        const QString& p = parts[i];
        if (p == QLatin1String("x") || p == QLatin1String("y") || p == QLatin1String("z")) {
            a.axis = p;
        } else if (p.startsWith(QLatin1Char('s')) && p.size() >= 2 && p.size() <= 5 && all(p.mid(1), isDigit)) {
            a.speed10 = p.mid(1).toInt();
        } else if (p.startsWith(QLatin1Char('r')) && p.size() >= 2 && p.size() <= 5 && all(p.mid(1), isDigit)) {
            a.range10 = p.mid(1).toInt();
        } else if (p.startsWith(QLatin1Char('t')) && isValidTrigger(p.mid(1))) {
            a.trigger = p.mid(1);
        } else if (p.startsWith(QLatin1Char('p'))) {
            const QString pv = p.mid(1);
            if (pv != QLatin1String("c") && pv != QLatin1String("lo") && pv != QLatin1String("hi"))
                return std::nullopt;
            a.pivot = pv;
        } else {
            return std::nullopt;
        }
    }
    return a;
}

std::optional<LightTag> parseLightToken(const QString& rest)
{
    const QStringList parts = rest.split(QLatin1Char('-'));
    if (parts.isEmpty() || parts[0].size() != 6 || !all(parts[0], isHex))
        return std::nullopt;
    LightTag l;
    l.rgbHex = parts[0].toLower();
    l.rangeFt = 20;
    l.behavior = QStringLiteral("on");

    for (int i = 1; i < parts.size(); ++i) {
        const QString& p = parts[i];
        if (p.startsWith(QLatin1Char('r')) && p.size() >= 2 && all(p.mid(1), isDigit)) {
            const int r = p.mid(1).toInt();
            if (r < 1 || r > 500)
                return std::nullopt;
            l.rangeFt = r;
        } else if (p.startsWith(QLatin1Char('b')) && isValidBehavior(p.mid(1))) {
            l.behavior = p.mid(1);
        } else if (p.startsWith(QLatin1Char('c')) && p.size() >= 2 && all(p.mid(1), isDigit)) {
            const int deg = p.mid(1).toInt();
            if (deg < 1 || deg > 89)
                return std::nullopt;
            l.coneDeg = deg;
        } else {
            return std::nullopt;
        }
    }
    return l;
}

std::optional<ModelTag> parseModelToken(const QString& rest)
{
    const QStringList parts = rest.split(QLatin1Char('-'));
    if (parts.size() < 2)
        return std::nullopt;
    const QString& pack = parts[0];
    if (pack.size() < 2 || pack.size() > 40 || !isSmall(pack[0]) || !all(pack, [](QChar c) { return isSmall(c) || isDigit(c); }))
        return std::nullopt;
    const QString& id = parts[1];
    if (id.isEmpty() || id.size() > 32 || !isSmall(id[0]) || !all(id, [](QChar c) { return isSmall(c) || isDigit(c) || c == QLatin1Char('_'); }))
        return std::nullopt;
    ModelTag m;
    m.pack = pack;
    m.id = id;
    m.trigger = QStringLiteral("always");
    for (int i = 2; i < parts.size(); ++i) {
        const QString& p = parts[i];
        if (p.startsWith(QLatin1Char('t')) && isValidTrigger(p.mid(1)))
            m.trigger = p.mid(1);
        else
            return std::nullopt;
    }
    return m;
}

} // namespace

bool mayHaveTag(const QString& group)
{
    return startOf(group) >= 0;
}

uint32_t systemKindForMarkerKey(const QString& key)
{
    if (key == QLatin1String("power")) return OSM_SYSTEM_POWER_PLANT;
    if (key == QLatin1String("shields")) return OSM_SYSTEM_SHIELDS;
    if (key == QLatin1String("capacitor")) return OSM_SYSTEM_CAPACITOR;
    if (key == QLatin1String("maneuver")) return OSM_SYSTEM_DRIVE;
    if (key == QLatin1String("sensors")) return OSM_SYSTEM_SENSORS;
    if (key == QLatin1String("life_support")) return OSM_SYSTEM_LIFE_SUPPORT;
    if (key == QLatin1String("fuel")) return OSM_SYSTEM_FUEL;
    if (key == QLatin1String("hold")) return OSM_SYSTEM_HOLD;
    if (key == QLatin1String("ftl")) return OSM_SYSTEM_FTL;
    return 0;
}

QString systemMarkerKey(const QString& group)
{
    static const QLatin1String kPrefix("#osm1-x-sys-");
    int pos = 0;
    while ((pos = startOf(group, pos)) >= 0) {
        const int end = endOfToken(group, pos);
        const QString token = group.mid(pos, end - pos);
        pos = end;
        if (!token.startsWith(kPrefix))
            continue;
        const QString key = token.mid(kPrefix.size());
        if (systemKindForMarkerKey(key) != 0)
            return key;
    }
    return QString();
}

bool mayHaveDisplayTag(const QString& group)
{
    int pos = 0;
    while ((pos = startOf(group, pos)) >= 0) {
        const int end = endOfToken(group, pos);
        const QString token = group.mid(pos, end - pos);
        if (!isReservedFamily(token))
            return true;
        pos = end;
    }
    return false;
}

AllTags parseAllTags(const QString& group, const Kinds& kinds)
{
    AllTags out;
    bool displaySeen = false;

    int pos = 0;
    while ((pos = startOf(group, pos)) >= 0) {
        const int end = endOfToken(group, pos);
        const QString token = group.mid(pos, end - pos);
        pos = end;

        if (token.startsWith(QLatin1String("#osm1-anim-"))) {
            if (!out.anim)
                out.anim = parseAnimToken(token.mid(11));
            continue;
        }
        if (token.startsWith(QLatin1String("#osm1-light-"))) {
            if (!out.light)
                out.light = parseLightToken(token.mid(12));
            continue;
        }
        if (token.startsWith(QLatin1String("#osm1-model-"))) {
            if (!out.model)
                out.model = parseModelToken(token.mid(12));
            continue;
        }
        if (token.startsWith(QLatin1String("#osm1-x-")) || token == QLatin1String("#osm1-x")) {
            continue;
        }

        // Display family: first display token wins (API 1.0 rule).
        if (displaySeen)
            continue;
        displaySeen = true;

        int digits = 4;
        while (digits < token.size() && isDigit(token.at(digits)))
            ++digits;
        if (digits == 4) {
            out.displayRefusal = QStringLiteral("form");
            continue;
        }
        bool isNumber = false;
        const uint ver = token.midRef(4, digits - 4).toUInt(&isNumber);
        const QStringRef prefix = token.leftRef(4);
        const bool ofPack = prefix == QLatin1String("#osm");
        if (!ofPack && prefix != QLatin1String("#osd")) {
            out.displayRefusal = QStringLiteral("form");
            continue;
        }
        if (!isNumber || (ofPack ? ver != 1 : (ver != 1 && ver != 2))) {
            out.displayRefusal = QStringLiteral("version");
            continue;
        }
        Tag tag;
        tag.version = int(ver);
        const bool allowV2 = ofPack || ver == 2;
        if (digits == token.size() || token.at(digits) != QLatin1Char('-') || !readDisplay(token.mid(digits + 1), ofPack, allowV2, &tag)) {
            out.displayRefusal = QStringLiteral("form");
            continue;
        }
        if (ofPack) {
            const mods::DisplayDef* def = nullptr;
            if ((mods::resolveDisplayPackKind(tag.pack.toStdString(), tag.kind.toStdString(), def) && def) ||
                kinds.contains(tag.pack + QLatin1Char(':') + tag.kind)) {
                out.display = tag;
                continue;
            }
            out.displayRefusal = QStringLiteral("pack");
            continue;
        }
        if (!kinds.contains(tag.kind)) {
            out.displayRefusal = QStringLiteral("kind");
            continue;
        }
        out.display = tag;
    }

    return out;
}

std::optional<Tag> parseTag(const QString& group, const Kinds& kinds, QString* refusal)
{
    const AllTags all = parseAllTags(group, kinds);
    if (refusal)
        *refusal = all.displayRefusal;
    return all.display;
}

} // namespace ship
