// When a usage limit resets, read from the words Claude's rate_limit error gives (Glenn, 2026-12-01: "Aurora is out of
// credits. I'd love to see when she resets!"). Claude's own message names the time in the zone Claude formats it in:
// "You've hit your weekly limit · resets Dec 3 at 12am (America/New_York)"; a five-hour limit can name only the hour
// ("resets 5pm (America/New_York)"). The rate_limit_event's resetsAt is the first source (driver.ts); this is the one
// used when the turn failed with no such event. No clock and no zone of its own: the time now and the zone to read a
// time with no zone in are arguments. A text it cannot read with certainty is no reset time: none is ever made up.

const kMonths = ['january', 'february', 'march', 'april', 'may', 'june', 'july', 'august', 'september', 'october',
    'november', 'december'];

// "resets", an optional "at"/"on", an optional month and day (with "at", a comma, or a space after it), the hour with
// optional minutes and am/pm, and an optional (IANA zone).
const kResets = new RegExp(
    String.raw`\bresets\s+(?:at\s+|on\s+)?` +
    String.raw`(?:([A-Za-z]{3,9})\.?\s+(\d{1,2})(?:st|nd|rd|th)?(?:\s*,\s*|\s+at\s+|\s+))?` +
    String.raw`(\d{1,2})(?::(\d{2}))?\s*([ap])\.?m\b\.?` +
    String.raw`(?:\s*\(([A-Za-z][A-Za-z0-9_+\-/]{0,63})\))?`, 'i');

const kDayMs = 24 * 60 * 60 * 1000;
// The latest a limit's reset can be from now: Claude's windows are five hours and a week. A date further off is a
// misreading, never a time to show.
const kLatestMs = 32 * kDayMs;

/** The wall clock of `zone` at `utcMs`, as the UTC milliseconds of the same wall time; undefined for a bad zone. */
function wallMs(zone: string, utcMs: number): number | undefined {
    let parts: Intl.DateTimeFormatPart[];
    try {
        parts = new Intl.DateTimeFormat('en-US', {
            timeZone: zone, hourCycle: 'h23', year: 'numeric', month: 'numeric', day: 'numeric',
            hour: 'numeric', minute: 'numeric', second: 'numeric',
        }).formatToParts(new Date(utcMs));
    } catch {
        return undefined;
    }
    const get = (type: string): number => Number(parts.find((p) => p.type === type)?.value);
    const fields = [get('year'), get('month'), get('day'), get('hour'), get('minute'), get('second')];
    if (fields.some((f) => !Number.isFinite(f))) return undefined;
    const [y, mo, d, h, mi, s] = fields as [number, number, number, number, number, number];
    return Date.UTC(y, mo - 1, d, h % 24, mi, s);
}

/** The UTC milliseconds at which `zone`'s clock reads the wall time `wall` (given as UTC milliseconds); a wall time a
 *  daylight-saving change skips or repeats takes the offset in force just after it. */
function zonedMs(zone: string, wall: number): number | undefined {
    const first = wallMs(zone, wall);
    if (first === undefined) return undefined;
    let utc = wall - (first - wall);
    const second = wallMs(zone, utc);
    if (second === undefined) return undefined;
    if (second !== wall) utc = wall - (second - utc);
    return utc;
}

/**
 * The reset time a rate-limit text names, Unix seconds, or undefined when it names none that can be read with
 * certainty. `nowMs` is the time now (milliseconds since 1970) and `localZone` the IANA zone of a time the text gives
 * with no zone. The year is the one that puts the time nearest after now (a day's slack for a time just passed), so
 * "resets Jan 2" read on 30 December is the coming January; a time further than 32 days off is no reset time.
 */
export function resetFromText(said: string, nowMs: number, localZone: string): number | undefined {
    const m = kResets.exec(said);
    if (m === null || !Number.isFinite(nowMs)) return undefined;
    const [, monthWord, dayWord, hourWord, minuteWord, half, zoneWord] = m;
    const zone = zoneWord ?? localZone;
    const hour12 = Number(hourWord);
    const minute = minuteWord === undefined ? 0 : Number(minuteWord);
    if (hour12 < 1 || hour12 > 12 || minute > 59 || half === undefined) return undefined;
    const hour = (hour12 % 12) + (half.toLowerCase() === 'p' ? 12 : 0);
    const today = wallMs(zone, nowMs);
    if (today === undefined) return undefined;
    const now = new Date(today);
    const year = now.getUTCFullYear();
    const candidates: number[] = [];
    if (monthWord !== undefined && dayWord !== undefined) {
        // A month's name or its abbreviation ("Dec", "Sept", "December"); any other word is no date.
        const word = monthWord.toLowerCase();
        const month = kMonths.findIndex((name) => name.startsWith(word));
        const day = Number(dayWord);
        if (month < 0 || day < 1 || day > 31) return undefined;
        for (const y of [year - 1, year, year + 1]) {
            const wall = Date.UTC(y, month, day, hour, minute);
            const back = new Date(wall);
            if (back.getUTCMonth() === month && back.getUTCDate() === day) candidates.push(wall);   // 29 Feb: leap years
        }
    } else {
        for (const shift of [0, 1]) {
            candidates.push(Date.UTC(year, now.getUTCMonth(), now.getUTCDate() + shift, hour, minute));
        }
    }
    for (const wall of candidates) {
        const at = zonedMs(zone, wall);
        if (at === undefined) return undefined;
        const earliest = monthWord === undefined ? nowMs : nowMs - kDayMs;
        if (at > earliest) return at - nowMs <= kLatestMs ? Math.floor(at / 1000) : undefined;
    }
    return undefined;
}
