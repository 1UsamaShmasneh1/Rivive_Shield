const utc = /^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$/;
const day = 24 * 60 * 60 * 1000;

export function isCanonicalUtc(value) {
  if (typeof value !== 'string' || !utc.test(value)) return false;
  const date = new Date(value);
  return Number.isFinite(date.getTime()) && date.toISOString() === value;
}

function offsetAt(format, instant) {
  const name = format.formatToParts(instant).find(part => part.type === 'timeZoneName').value;
  return name === 'GMT' ? '+00:00' : name.slice(3);
}

export function localTimeChoices(local) {
  if (typeof local !== 'string' || !isCanonicalUtc(local + ':00.000Z')) return [];
  const first = new Date(local);
  const [year, month, date, hour, minute] = local.split(/[-T:]/).map(Number);
  const matches = instant => instant.getFullYear() === year && instant.getMonth() + 1 === month &&
    instant.getDate() === date && instant.getHours() === hour && instant.getMinutes() === minute;
  // Date advances through a gap and picks the earlier occurrence of a repeated time.
  if (!matches(first)) return [];
  const instants = [first];
  const nextDay = new Date(first.getTime() + day);
  const change = nextDay.getTimezoneOffset() - first.getTimezoneOffset();
  if (change > 0) {
    const later = new Date(first.getTime() + change * 60000);
    if (matches(later)) instants.push(later);
  }
  const format = new Intl.DateTimeFormat('en-GB', {timeZoneName: 'longOffset'});
  return instants.map(instant => ({utc: instant.toISOString(), offset: offsetAt(format, instant)}))
    .filter(choice => isCanonicalUtc(choice.utc));
}

export function bookingTime(value, zone) {
  if (!isCanonicalUtc(value)) throw new TypeError('Invalid booking UTC timestamp');
  const instant = Date.parse(value);
  const format = new Intl.DateTimeFormat('en-GB', {
    year: 'numeric', month: '2-digit', day: '2-digit', hour: '2-digit', minute: '2-digit',
    hourCycle: 'h23', timeZone: zone
  });
  const local = format.format(instant);
  const offsets = new Intl.DateTimeFormat('en-GB', {timeZone: zone, timeZoneName: 'longOffset'});
  // Keep repeated clock readings distinguishable in both the schedule and saved requests.
  if (offsetAt(offsets, instant - day) !== offsetAt(offsets, instant + day)) {
    return local + ' (UTC' + offsetAt(offsets, instant) + ')';
  }
  return local;
}
