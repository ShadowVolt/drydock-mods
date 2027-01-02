// SPDX-License-Identifier: MIT
#include "manifest.h"

#include "osm.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <cmath>

namespace mods {

namespace {

struct Wrong
{
    QString why;
};
[[noreturn]] void wrong(const QString& field, const char* what)
{
    throw Wrong{field + QLatin1Char(' ') + QLatin1String(what)};
}

// Forms from api/manifest.schema.json (API 1.1).
const char* const kId = "^[a-z][a-z0-9-]{1,39}\\z";
const char* const kModelPackId = "^[a-z][a-z0-9]{1,39}\\z";
const char* const kTagId = "^[a-z][a-z0-9]{1,15}\\z";
const char* const kValue = "^[a-z0-9][a-z0-9.-]{0,31}\\z";
const char* const kFile = "^[A-Za-z0-9_][A-Za-z0-9_.-]{0,99}\\z";
const char* const kSha256 = "^[0-9a-f]{64}\\z";
const char* const kVersion = "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\z";
const char* const kKind = "^[a-z]{1,31}\\z";
const char* const kFunction = "^[A-Za-z_][A-Za-z0-9_.$]{0,999}\\z";

bool fits(const QString& text, const char* form)
{
    return QRegularExpression(QLatin1String(form)).match(text).hasMatch();
}

bool isValidPackType(const QString& pt)
{
    return pt == QLatin1String("voice") || pt == QLatin1String("klaxon") || pt == QLatin1String("models") ||
           pt == QLatin1String("displays") || pt == QLatin1String("npc");
}

bool isValidModIcon(const QString& icon)
{
    return icon == QLatin1String("display") || icon == QLatin1String("hologram") || icon == QLatin1String("motion") ||
           icon == QLatin1String("light") || icon == QLatin1String("model") || icon == QLatin1String("audio") ||
           icon == QLatin1String("particle") || icon == QLatin1String("flame") || icon == QLatin1String("trigger") ||
           icon == QLatin1String("marker") || icon == QLatin1String("zone") || icon == QLatin1String("wrench");
}

bool isValidModCategory(const QString& c)
{
    return c == QLatin1String("displays") || c == QLatin1String("motion") || c == QLatin1String("lights") ||
           c == QLatin1String("models") || c == QLatin1String("audio") || c == QLatin1String("effects") ||
           c == QLatin1String("utility");
}

bool isValidParamType(const QString& t)
{
    return t == QLatin1String("choice") || t == QLatin1String("number") || t == QLatin1String("range") ||
           t == QLatin1String("color") || t == QLatin1String("toggle") || t == QLatin1String("axis") ||
           t == QLatin1String("trigger") || t == QLatin1String("text") || t == QLatin1String("pack-ref");
}

bool isValidGizmoKind(const QString& k)
{
    return k == QLatin1String("panel") || k == QLatin1String("hologram") || k == QLatin1String("motion") ||
           k == QLatin1String("light") || k == QLatin1String("model") || k == QLatin1String("sphere") ||
           k == QLatin1String("cone") || k == QLatin1String("pin") || k == QLatin1String("box");
}

QJsonValue field(const QJsonObject& in, const char* name, const QString& where)
{
    const QJsonValue v = in.value(QLatin1String(name));
    if (v.isUndefined())
        wrong(where + QLatin1String(name), "is missing");
    return v;
}

QString text(const QJsonObject& in, const char* name, const QString& where, const char* form)
{
    const QJsonValue v = field(in, name, where);
    if (!v.isString() || !fits(v.toString(), form))
        wrong(where + QLatin1String(name), "isn't of the right form");
    return v.toString();
}

QString words(const QJsonObject& in, const char* name, const QString& where, int most)
{
    const QJsonValue v = field(in, name, where);
    const int letters = v.toString().toUcs4().size();
    if (!v.isString() || letters < 1 || letters > most)
        wrong(where + QLatin1String(name), "is empty or too long");
    return v.toString();
}

QJsonArray list(const QJsonObject& in, const char* name, const QString& where, int most)
{
    const QJsonValue v = field(in, name, where);
    if (!v.isArray() || v.toArray().size() > most)
        wrong(where + QLatin1String(name), "isn't a list, or is too long");
    return v.toArray();
}

bool yesOrNo(const QJsonObject& in, const char* name, const QString& where)
{
    const QJsonValue v = field(in, name, where);
    if (!v.isBool())
        wrong(where + QLatin1String(name), "isn't true or false");
    return v.toBool();
}

int whole(const QJsonValue& v, int least, int most, const QString& where)
{
    const double d = v.toDouble(-1);
    if (!v.isDouble() || d != std::floor(d) || d < least || d > most)
        wrong(where, "isn't a whole number in its range");
    return int(d);
}

QJsonObject object(const QJsonValue& v, const QString& where)
{
    if (!v.isObject())
        wrong(where, "isn't an object");
    return v.toObject();
}

void once(QSet<QString>& seen, const QString& what, const QString& where)
{
    if (seen.contains(what))
        wrong(where, "is there twice");
    seen.insert(what);
}

uint32_t useOf(const QString& word)
{
    if (word == QLatin1String("ship"))
        return UseShip;
    if (word == QLatin1String("shape"))
        return UseShape;
    if (word == QLatin1String("contacts"))
        return UseContacts;
    if (word == QLatin1String("events"))
        return UseEvents;
    if (word == QLatin1String("panels"))
        return UsePanels;
    if (word == QLatin1String("holograms"))
        return UseHolograms;
    if (word == QLatin1String("mixins"))
        return UseMixins;
    if (word == QLatin1String("audio"))
        return UseAudio;
    if (word == QLatin1String("effects"))
        return UseEffects;
    if (word == QLatin1String("lights"))
        return UseLights;
    if (word == QLatin1String("parts"))
        return UseParts;
    if (word == QLatin1String("packs"))
        return UsePacks;
    if (word == QLatin1String("view"))
        return UseView;
    if (word == QLatin1String("starmap"))
        return UseStarmap;
    if (word == QLatin1String("combat"))
        return UseCombat;
    if (word == QLatin1String("music"))
        return UseMusic;
    if (word == QLatin1String("files"))
        return UseFiles;
    if (word == QLatin1String("actors"))
        return UseActors;
    if (word == QLatin1String("world"))
        return UseWorld;
    if (word == QLatin1String("ui"))
        return UseUi;
    if (word == QLatin1String("storage"))
        return UseStorage;
    return 0;
}

Manifest read(const QJsonObject& in)
{
    const QString top;
    Manifest m;
    m.id = text(in, "id", top, kId);
    m.name = words(in, "name", top, 60);
    m.version = text(in, "version", top, kVersion);
    const QJsonArray api = list(in, "api", top, 2);
    if (api.size() != 2)
        wrong(QStringLiteral("api"), "isn't two numbers");
    m.apiMajor = whole(api.at(0), 1, 65535, QStringLiteral("api"));
    m.apiMinor = whole(api.at(1), 0, 65535, QStringLiteral("api"));
    if (isNewer(m))
        return m;

    m.description = words(in, "description", top, 400);

    if (m.id == QLatin1String("sys"))
        wrong(QStringLiteral("id"), "is a reserved name");

    // Optional API 1.2 "tag_id": non-hyphenated display pack tag identifier (2..16 chars).
    const QJsonValue tagIdVal = in.value(QStringLiteral("tag_id"));
    if (!tagIdVal.isUndefined()) {
        if (!tagIdVal.isString() || !fits(tagIdVal.toString(), kTagId))
            wrong(QStringLiteral("tag_id"), "isn't of the right form");
        if (isReservedDisplayPackId(tagIdVal.toString()))
            wrong(QStringLiteral("tag_id"), "is a reserved display pack name");
        m.tagId = tagIdVal.toString();
    }

    // Optional API 1.1 "kind": "mod" | "assets" (default "mod").
    const QJsonValue kindVal = in.value(QStringLiteral("kind"));
    if (kindVal.isUndefined()) {
        m.kind = QStringLiteral("mod");
    } else if (kindVal.isString() && (kindVal.toString() == QLatin1String("mod") || kindVal.toString() == QLatin1String("assets"))) {
        m.kind = kindVal.toString();
    } else {
        wrong(QStringLiteral("kind"), "must be \"mod\" or \"assets\"");
    }

    // Optional API 1.3 "default_enabled": boolean (default true).
    const QJsonValue defaultEnabledVal = in.value(QStringLiteral("default_enabled"));
    if (!defaultEnabledVal.isUndefined()) {
        if (!defaultEnabledVal.isBool())
            wrong(QStringLiteral("default_enabled"), "isn't true or false");
        m.defaultEnabled = defaultEnabledVal.toBool();
    }

    // Optional API 1.1 "pack_type": "voice" | "klaxon" | "models" | "displays" | "npc".
    const QJsonValue packTypeVal = in.value(QStringLiteral("pack_type"));
    if (!packTypeVal.isUndefined()) {
        if (!packTypeVal.isString())
            wrong(QStringLiteral("pack_type"), "isn't of the right form");
        const QString pt = packTypeVal.toString();
        if (!isValidPackType(pt))
            wrong(QStringLiteral("pack_type"), "isn't a known pack type");
        m.packType = pt;
    }

    // Enforce non-hyphenated "models" / "displays" pack IDs and reserved display pack IDs.
    if ((m.packType == QLatin1String("models") || m.packType == QLatin1String("displays")) && !fits(m.id, kModelPackId))
        wrong(QStringLiteral("id"), "cannot contain hyphens for a models or displays pack");
    if (m.packType == QLatin1String("displays") && isReservedDisplayPackId(m.id))
        wrong(QStringLiteral("id"), "is a reserved display pack name");

    QSet<QString> seen;
    const QJsonArray displays = list(in, "displays", top, 32);
    for (int i = 0; i < displays.size(); ++i) {
        const QString where = QStringLiteral("displays[%1]").arg(i);
        const QJsonObject o = object(displays.at(i), where);
        DisplayKind d;
        d.kind = text(o, "kind", where + QLatin1Char('.'), kKind);
        d.hologram = yesOrNo(o, "hologram", where + QLatin1Char('.'));
        once(seen, d.kind, where);
        m.displays.append(d);
    }
    if (!m.displays.isEmpty() && isReservedDisplayPackId(m.id))
        wrong(QStringLiteral("id"), "is a reserved display pack name");

    // Optional Wave 2 "objects[]" and "behaviors[]" declarations (allowed on "kind": "mod", empty/absent on "assets").
    QSet<QString> seenItemIds;
    const auto validateModItems = [&](const char* key, QSet<QString>& itemIds) {
        const QJsonValue arrVal = in.value(QLatin1String(key));
        if (arrVal.isUndefined())
            return;
        if (!arrVal.isArray() || arrVal.toArray().size() > 64)
            wrong(QLatin1String(key), "isn't a list, or is too long");
        const QJsonArray arr = arrVal.toArray();
        if (m.isAssets() && !arr.isEmpty())
            wrong(QLatin1String(key), "must be empty for an asset pack");
        const QString customPrefix = QStringLiteral("#osm1-x-%1-").arg(m.id);
        for (int i = 0; i < arr.size(); ++i) {
            const QString where = QStringLiteral("%1[%2]").arg(QLatin1String(key)).arg(i);
            const QString inside = where + QLatin1Char('.');
            const QJsonObject o = object(arr.at(i), where);
            const QString id = text(o, "id", inside, "^[a-z][a-z0-9-]{0,31}\\z");
            once(itemIds, id, where);
            words(o, "name", inside, 60);
            words(o, "description", inside, 240);
            bool isRuntimeHidden = false;
            if (QLatin1String(key) == QLatin1String("objects")) {
                const QJsonValue rhVal = o.value(QStringLiteral("runtime_hidden"));
                if (!rhVal.isUndefined()) {
                    if (!rhVal.isBool())
                        wrong(inside + QStringLiteral("runtime_hidden"), "isn't true or false");
                    isRuntimeHidden = rhVal.toBool();
                }
            }
            const QString cat = field(o, "category", inside).toString();
            if (!isValidModCategory(cat))
                wrong(inside + QStringLiteral("category"), "isn't a known category");
            const QString icon = field(o, "icon", inside).toString();
            if (!isValidModIcon(icon))
                wrong(inside + QStringLiteral("icon"), "isn't a known icon");
            const QJsonObject gizmo = object(field(o, "gizmo", inside), inside + QStringLiteral("gizmo"));
            if (!isValidGizmoKind(field(gizmo, "kind", inside + QStringLiteral("gizmo.")).toString()))
                wrong(inside + QStringLiteral("gizmo.kind"), "isn't a known gizmo kind");
            const QJsonObject tag = object(field(o, "tag", inside), inside + QStringLiteral("tag"));
            const QString family = field(tag, "family", inside + QStringLiteral("tag.")).toString();
            const QString prefix = field(tag, "prefix", inside + QStringLiteral("tag.")).toString();
            const QString format = field(tag, "format", inside + QStringLiteral("tag.")).toString();
            if (family == QLatin1String("custom")) {
                if (!prefix.startsWith(customPrefix) || !format.startsWith(customPrefix))
                    wrong(inside + QStringLiteral("tag"), "must start with #osm1-x-<mod.id>- for custom family");
            } else if (family != QLatin1String("display") && family != QLatin1String("anim") &&
                       family != QLatin1String("light") && family != QLatin1String("model")) {
                wrong(inside + QStringLiteral("tag.family"), "isn't a known tag family");
            }
            if (isRuntimeHidden && family != QLatin1String("custom"))
                wrong(inside + QStringLiteral("runtime_hidden"), "requires tag.family \"custom\"");
            if (isRuntimeHidden && !prefix.isEmpty() && !m.runtimeHiddenPrefixes.contains(prefix))
                m.runtimeHiddenPrefixes.append(prefix);
            const QJsonValue paramsVal = o.value(QStringLiteral("params"));
            if (!paramsVal.isUndefined()) {
                if (!paramsVal.isArray() || paramsVal.toArray().size() > 16)
                    wrong(inside + QStringLiteral("params"), "isn't a list, or has more than 16 items");
                const QJsonArray params = paramsVal.toArray();
                for (int pi = 0; pi < params.size(); ++pi) {
                    const QString pWhere = QStringLiteral("%1params[%2].").arg(inside).arg(pi);
                    const QJsonObject po = object(params.at(pi), pWhere);
                    text(po, "id", pWhere, "^[a-z][a-z0-9_-]{0,23}\\z");
                    words(po, "name", pWhere, 40);
                    const QString pType = field(po, "type", pWhere).toString();
                    if (!isValidParamType(pType))
                        wrong(pWhere + QStringLiteral("type"), "isn't a known param type");
                    if (pType == QLatin1String("text")) {
                        const QJsonValue defVal = field(po, "default", pWhere);
                        if (!defVal.isString() || !fits(defVal.toString(), "^\\S{0,32}\\z"))
                            wrong(pWhere + QStringLiteral("default"), "must be at most 32 chars with no whitespace");
                    }
                }
            }
        }
    };
    validateModItems("objects", seenItemIds);
    validateModItems("behaviors", seenItemIds);

    const QJsonArray uses = list(in, "uses", top, 32);
    for (const QJsonValue& v : uses) {
        const uint32_t use = useOf(v.toString());
        if (!use || (m.uses & use))
            wrong(QStringLiteral("uses"), "has a word that isn't known, or one twice");
        m.uses |= use;
    }

    const QJsonValue nativeVal = field(in, "native", top);
    if (!nativeVal.isNull()) {
        if (!nativeVal.isString() || !fits(nativeVal.toString(), kFile))
            wrong(QStringLiteral("native"), "isn't of the right form");
        m.native = nativeVal.toString();
    }

    const QJsonValue nativeLinuxVal = in.value(QStringLiteral("native_linux"));
    if (!nativeLinuxVal.isUndefined() && !nativeLinuxVal.isNull()) {
        if (!nativeLinuxVal.isString() || !fits(nativeLinuxVal.toString(), kFile))
            wrong(QStringLiteral("native_linux"), "isn't of the right form");
        m.nativeLinux = nativeLinuxVal.toString();
    }

    if (!field(in, "preview", top).isNull())
        m.preview = text(in, "preview", top, kFile);

    const QJsonValue wasmVal = in.value(QStringLiteral("wasm"));
    if (!wasmVal.isUndefined() && !wasmVal.isNull()) {
        if (!wasmVal.isString() || !fits(wasmVal.toString(), kFile))
            wrong(QStringLiteral("wasm"), "isn't of the right form");
        m.wasm = wasmVal.toString();
    }

    if (m.isAssets()) {
        if (!m.native.isEmpty())
            wrong(QStringLiteral("native"), "must be null for an asset pack");
        if (!m.nativeLinux.isEmpty())
            wrong(QStringLiteral("native_linux"), "must be null or omitted for an asset pack");
        if (!m.preview.isEmpty())
            wrong(QStringLiteral("preview"), "must be null for an asset pack");
        if (!m.wasm.isEmpty())
            wrong(QStringLiteral("wasm"), "must be null or omitted for an asset pack");
    } else if (m.uses & UseMixins) {
        if (m.native.isEmpty() && m.nativeLinux.isEmpty())
            wrong(QStringLiteral("native"), "is required when \"mixins\" is in uses");
    } else if (m.native.isEmpty() && m.nativeLinux.isEmpty() && m.wasm.isEmpty() && m.preview.isEmpty()) {
        wrong(QStringLiteral("native"), "must be set, or one of native_linux, wasm, or preview");
    }

    seen.clear();
    const QJsonArray options = list(in, "options", top, 32);
    for (int i = 0; i < options.size(); ++i) {
        const QString where = QStringLiteral("options[%1]").arg(i), inside = where + QLatin1Char('.');
        const QJsonObject o = object(options.at(i), where);
        Option option;
        option.id = text(o, "id", inside, kId);
        option.name = words(o, "name", inside, 60);
        if (!o.value(QStringLiteral("description")).isUndefined())
            option.description = words(o, "description", inside, 160);
        once(seen, option.id, where);

        const QJsonValue typeVal = o.value(QStringLiteral("type"));
        if (typeVal.isUndefined()) {
            option.type = QStringLiteral("choice");
        } else if (typeVal.isString() && (typeVal.toString() == QLatin1String("choice") || typeVal.toString() == QLatin1String("folder") || typeVal.toString() == QLatin1String("pack-ref"))) {
            option.type = typeVal.toString();
        } else {
            wrong(inside + QStringLiteral("type"), "isn't a known option type");
        }

        if (option.type == QLatin1String("choice")) {
            option.byDefault = text(o, "default", inside, kValue);
            const QJsonArray choices = list(o, "choices", inside, 32);
            if (choices.size() < 2)
                wrong(inside + QStringLiteral("choices"), "has fewer than two");
            QSet<QString> values;
            for (int k = 0; k < choices.size(); ++k) {
                const QString place = QStringLiteral("%1choices[%2]").arg(inside).arg(k);
                const QJsonObject c = object(choices.at(k), place);
                Choice choice;
                choice.value = text(c, "value", place + QLatin1Char('.'), kValue);
                choice.name = words(c, "name", place + QLatin1Char('.'), 60);
                once(values, choice.value, place);
                option.choices.append(choice);
            }
            if (!values.contains(option.byDefault))
                wrong(inside + QStringLiteral("default"), "isn't one of the choices");
        } else if (option.type == QLatin1String("pack-ref")) {
            const QJsonValue ptVal = field(o, "pack_type", inside);
            if (!ptVal.isString() || !isValidPackType(ptVal.toString()))
                wrong(inside + QStringLiteral("pack_type"), "isn't a known pack type");
            option.packType = ptVal.toString();
            const QJsonValue defVal = o.value(QStringLiteral("default"));
            if (!defVal.isUndefined()) {
                if (!defVal.isString() || !fits(defVal.toString(), kId))
                    wrong(inside + QStringLiteral("default"), "isn't of the right form");
                option.byDefault = defVal.toString();
            }
        }
        m.options.append(option);
    }

    seen.clear();
    const QJsonArray mixins = list(in, "mixins", top, 256);
    if (!mixins.isEmpty() && !(m.uses & UseMixins))
        wrong(QStringLiteral("mixins"), "has some, but uses hasn't \"mixins\"");
    for (int i = 0; i < mixins.size(); ++i) {
        const QString where = QStringLiteral("mixins[%1]").arg(i), inside = where + QLatin1Char('.');
        const QJsonObject o = object(mixins.at(i), where);
        Mixin mixin;
        mixin.function = text(o, "function", inside, kFunction).toLatin1();
        once(seen, QString::fromLatin1(mixin.function), where);
        const QJsonArray prints = list(o, "fingerprints", inside, 4096);
        for (const QJsonValue& v : prints) {
            if (!fits(v.toString(), kSha256))
                wrong(inside + QStringLiteral("fingerprints"), "has one that isn't of the right form");
            mixin.fingerprints << v.toString();
        }
        mixin.order = whole(field(o, "order", inside), 0, 1000, inside + QStringLiteral("order"));
        mixin.alone = yesOrNo(o, "alone", inside);
        m.mixins.append(mixin);
    }

    const QJsonObject files = object(field(in, "files", top), QStringLiteral("files"));
    if (files.size() > 512)
        wrong(QStringLiteral("files"), "has more than 512");
    for (auto f = files.begin(); f != files.end(); ++f) {
        if (!fits(f.key(), kFile) || !fits(f.value().toString(), kSha256))
            wrong(QStringLiteral("files"), "has one that isn't of the right form");
        m.files.insert(f.key(), f.value().toString().toLatin1());
    }
    return m;
}

} // namespace

bool isReservedDisplayPackId(const QString& id)
{
    return id == QLatin1String("anim") || id == QLatin1String("light") || id == QLatin1String("model") ||
           id == QLatin1String("x") || id == QLatin1String("sys");
}

bool isNewer(const Manifest& mod)
{
    return mod.apiMajor != OSM_API_MAJOR || mod.apiMinor > OSM_API_MINOR;
}

std::optional<Manifest> readManifest(const QByteArray& json, QString* why)
{
    if (json.size() > kMostManifestBytes) {
        if (why)
            *why = QStringLiteral("it is over 256 KB");
        return std::nullopt;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &error);
    if (!doc.isObject()) {
        if (why)
            *why = error.error == QJsonParseError::NoError ? QStringLiteral("it isn't an object") : error.errorString();
        return std::nullopt;
    }
    try {
        return read(doc.object());
    } catch (const Wrong& w) {
        if (why)
            *why = w.why;
        return std::nullopt;
    }
}

} // namespace mods
