import {isCanonicalUtc, localTimeChoices} from './time.mjs';

export function toUtc(local, offset) {
  const choices = localTimeChoices(local);
  if (!choices.length) throw new Error('This local date or time does not exist. Choose another time.');
  if (choices.length === 1 && !offset) return choices[0].utc;
  const selected = choices.find(choice => choice.offset === offset);
  if (!selected) throw new Error('Choose a valid UTC offset for this ambiguous local time.');
  return selected.utc;
}

export function makeRequest({roomId, startsAt, endsAt, startOffset, endOffset, label}) {
  if (!roomId || !label?.trim()) throw new Error('Choose a room and enter a label.');
  const start = toUtc(startsAt, startOffset);
  const end = toUtc(endsAt, endOffset);
  if (start >= end) throw new Error('End must be after start.');
  return {roomId, startsAt: start, endsAt: end, label};
}

const pendingPrefix = 'rivive.booking.pending.v1.';
const payloadFields = ['roomId', 'startsAt', 'endsAt', 'label'];

function samePayload(left, right) {
  return payloadFields.every(field => left[field] === right[field]);
}

function readAttempt(raw, requestId) {
  const request = JSON.parse(raw);
  if (!requestId || request?.requestId !== requestId ||
      Object.keys(request).length !== payloadFields.length + 1 ||
      typeof request.roomId !== 'string' || !request.roomId || typeof request.label !== 'string' ||
      !isCanonicalUtc(request.startsAt) || !isCanonicalUtc(request.endsAt) ||
      request.startsAt >= request.endsAt) {
    throw new Error('The saved booking request could not be read.');
  }
  return {raw, request};
}

export function pendingRequests(storage) {
  const attempts = [];
  let hasUnreadable = false;
  for (let index = 0; index < storage.length; index++) {
    const key = storage.key(index);
    if (!key?.startsWith(pendingPrefix)) continue;
    try {
      attempts.push(readAttempt(storage.getItem(key), key.slice(pendingPrefix.length)));
    } catch {
      // Keep the original entry and allow manual recovery of the other requests.
      hasUnreadable = true;
    }
  }
  return {attempts, hasUnreadable};
}

export function prepareRequest(storage, payload, newId = () => crypto.randomUUID()) {
  const {attempts, hasUnreadable} = pendingRequests(storage);
  const existing = attempts.find(({request}) => samePayload(request, payload));
  if (existing) return {attempt: existing, isNew: false};
  // An unreadable entry might represent this same booking under an existing ID.
  if (hasUnreadable) throw new Error('A saved booking request could not be read.');
  const request = {requestId: newId(), ...payload};
  const key = pendingPrefix + request.requestId;
  if (storage.getItem(key) !== null) throw new Error('Booking request ID is already in use.');
  const raw = JSON.stringify(request);
  storage.setItem(key, raw);
  return {attempt: {request, raw}, isNew: true};
}

export async function postPending(storage, {request, raw}, callApi) {
  const {requestId} = request;
  const key = pendingPrefix + requestId;
  if (storage.getItem(key) !== raw) {
    throw new Error('The saved request changed. Reload and review it before retrying.');
  }
  const {status, body} = await callApi('/api/bookings', {
    method: 'POST',
    headers: {'Content-Type': 'application/json'},
    body: raw
  });
  const booking = body?.booking;
  if (![200, 201].includes(status) || booking?.id !== requestId ||
      !samePayload(booking, request) || !isCanonicalUtc(booking.createdAt)) {
    throw new Error('Booking receipt could not be verified.');
  }
  // A confirmed receipt stays valid even if browser storage becomes unavailable.
  let removed = false;
  try {
    if (storage.getItem(key) === raw) {
      storage.removeItem(key);
      removed = true;
    }
  } catch {
    // The caller reports the cleanup failure separately from booking confirmation.
  }
  return {status, booking, removed};
}
