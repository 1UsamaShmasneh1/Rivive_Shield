import {test} from 'node:test';
import assert from 'node:assert/strict';
import {toUtc, makeRequest, pendingRequests, postPending, prepareRequest} from './request.mjs';
import {bookingTime, localTimeChoices} from './time.mjs';
process.env.TZ='Asia/Jerusalem';
test('local booking is sent as canonical UTC',()=>assert.equal(toUtc('2026-12-21T11:00'),'2026-12-21T09:00:00.000Z'));
test('invalid date and DST gap are rejected',()=>{
  assert.throws(()=>toUtc('2026-02-29T11:00'));
  assert.throws(()=>toUtc('2026-03-27T02:30'),/does not exist/);
});
test('a repeated Jerusalem time requires one of the two offsets, in chronological order', () => {
  const local = '2026-10-25T01:30';
  const choices = localTimeChoices(local);
  assert.deepEqual(choices, [
    {offset: '+03:00', utc: '2026-10-24T22:30:00.000Z'},
    {offset: '+02:00', utc: '2026-10-24T23:30:00.000Z'}
  ]);
  assert.throws(() => toUtc(local), /ambiguous/);
  assert.throws(() => toUtc(local, '+01:00'), /offset/);
  for (const {offset, utc} of choices) {
    assert.equal(toUtc(local, offset), utc);
    assert.equal(bookingTime(utc, 'Asia/Jerusalem'), '25/10/2026, 01:30 (UTC' + offset + ')');
  }
});

test('start and end are chosen independently and compared in UTC across a clock change', () => {
  const values = {
    roomId: 'r', label: 'Fold', startsAt: '2026-10-25T01:50', endsAt: '2026-10-25T01:10',
    startOffset: '+03:00', endOffset: '+02:00'
  };
  assert.deepEqual(makeRequest(values), {
    roomId: 'r', label: 'Fold', startsAt: '2026-10-24T22:50:00.000Z', endsAt: '2026-10-24T23:10:00.000Z'
  });
  assert.throws(() => makeRequest({...values, endOffset: ''}), /ambiguous/);
  assert.throws(() => makeRequest({...values, startOffset: ''}), /ambiguous/);
  assert.throws(() => makeRequest({...values, startOffset: '+02:00'}), /after start/);
  assert.throws(() => makeRequest({...values, startsAt: '2026-03-27T02:30'}), /does not exist/);
});

test('an offset choice survives a reload as exact UTC bytes even if the device timezone changes', async () => {
  const storage = session();
  const booking = makeRequest({
    roomId: 'r', label: 'Fold', startsAt: '2026-10-25T01:30', endsAt: '2026-10-25T02:00',
    startOffset: '+02:00'
  });
  prepareRequest(storage, booking, () => 'fold');
  const raw = storage.getItem(storage.key(0));
  const zone = process.env.TZ;
  try {
    process.env.TZ = 'UTC';
    const [saved] = pendingRequests(storage).attempts;
    assert.equal(saved.request.startsAt, '2026-10-24T23:30:00.000Z');
    await postPending(storage, saved, async (_, options) => {
      assert.equal(options.body, raw);
      return {status: 200, body: {booking: {id: 'fold', ...booking, createdAt: receipt.createdAt}}};
    });
    assert.equal(storage.length, 0);
  } finally {
    process.env.TZ = zone;
  }
});

test('a half-hour clock change uses the device offsets', () => {
  const zone = process.env.TZ;
  try {
    process.env.TZ = 'Australia/Lord_Howe';
    assert.deepEqual(localTimeChoices('2026-04-05T01:50'), [
      {offset: '+11:00', utc: '2026-04-04T14:50:00.000Z'},
      {offset: '+10:30', utc: '2026-04-04T15:20:00.000Z'}
    ]);
  } finally {
    process.env.TZ = zone;
  }
});
test('end must follow start',()=>assert.throws(()=>makeRequest({roomId:'r',label:'Label',startsAt:'2026-12-21T12:00',endsAt:'2026-12-21T11:00'}),/after start/));
function session() {
  const records = new Map();
  return {
    get length() { return records.size; },
    key: index => [...records.keys()][index],
    getItem: key => records.get(key) ?? null,
    setItem: (key, value) => records.set(key, value),
    removeItem: key => records.delete(key)
  };
}

const payload = {
  roomId: 'room-01', label: ' A ',
  startsAt: '2026-12-21T08:00:00.000Z', endsAt: '2026-12-21T09:00:00.000Z'
};
const receipt = {id: 'a', ...payload, createdAt: '2026-12-20T10:00:00.000Z'};

test('restore and identical form submission preserve each outstanding request without sending', () => {
  const storage = session();
  storage.setItem('some-other-app', 'untouched');
  const first = prepareRequest(storage, payload, () => 'a');
  const other = prepareRequest(storage, {...payload, label: 'B'}, () => 'b');
  assert.deepEqual(pendingRequests(storage), {attempts: [first.attempt, other.attempt], hasUnreadable: false});
  assert.deepEqual(prepareRequest(storage, payload, () => assert.fail('new ID allocated')),
    {attempt: first.attempt, isNew: false});
});

test('manual retry sends identical stored bytes and removes only the confirmed request', async () => {
  const storage = session();
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  prepareRequest(storage, {...payload, label: 'B'}, () => 'b');
  const saved = storage.getItem(storage.key(0));
  const wire = [];
  await assert.rejects(postPending(storage, attempt, async (_, options) => {
    wire.push(options.body);
    throw new Error('Response lost');
  }));
  const {attempts} = pendingRequests(storage);
  assert.equal(attempts.length, 2);
  const result = await postPending(storage, attempts[0], async (_, options) => {
    wire.push(options.body);
    return {status: 200, body: {booking: receipt}};
  });
  assert.deepEqual(wire, [saved, saved]);
  assert.deepEqual(result, {status: 200, booking: receipt, removed: true});
  assert.deepEqual(pendingRequests(storage).attempts.map(({request}) => request.requestId), ['b']);
});

test('only a 200 or 201 receipt with matching fields and a valid creation time clears storage', async () => {
  const storage = session();
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  const wrong = Object.keys(receipt).map(field => ({...receipt, [field]: 'wrong'}));
  for (const booking of [null, {}, ...wrong]) {
    await assert.rejects(postPending(storage, attempt, async () => ({status: 200, body: {booking}})), /receipt/);
  }
  for (const status of [202, 409, 500, 503]) {
    await assert.rejects(postPending(storage, attempt, async () => ({status, body: {booking: receipt}})), /receipt/);
  }
  assert.equal(pendingRequests(storage).attempts.length, 1);
  const result = await postPending(storage, attempt, async () => ({status: 201, body: {booking: receipt}}));
  assert.equal(result.removed, true);
  assert.equal(storage.length, 0);
});

test('unavailable storage prevents preparation and a cleanup error preserves confirmed success', async () => {
  const storage = session();
  const unavailable = () => { throw new Error('Storage unavailable'); };
  assert.throws(() => prepareRequest({...storage, setItem: unavailable}, payload, () => 'a'), /Storage/);
  assert.equal(storage.length, 0);
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  storage.removeItem = unavailable;
  const result = await postPending(storage, attempt, async () => ({status: 201, body: {booking: receipt}}));
  assert.deepEqual(result, {status: 201, booking: receipt, removed: false});
  assert.equal(pendingRequests(storage).attempts.length, 1);
});

test('a corrupt entry blocks new IDs but preserves manual retry for valid entries', async () => {
  const storage = session();
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  const damaged = 'rivive.booking.pending.v1.b';
  storage.setItem(damaged, '{');
  const {attempts, hasUnreadable} = pendingRequests(storage);
  assert.equal(hasUnreadable, true);
  assert.deepEqual(attempts, [attempt]);
  assert.throws(() => prepareRequest(storage, {...payload, label: 'B'}, () => assert.fail()), /could not be read/);
  await postPending(storage, attempts[0], async () => ({status: 200, body: {booking: receipt}}));
  assert.equal(storage.length, 1);
  assert.equal(storage.getItem(damaged), '{');
});

test('a changed or missing saved request cannot be sent from a stale Retry button', async () => {
  const storage = session();
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  const key = storage.key(0);
  const changed = JSON.stringify({...attempt.request, label: 'Changed'});
  storage.setItem(key, changed);
  const unexpectedPost = () => assert.fail('A stale request was sent');
  await assert.rejects(postPending(storage, attempt, unexpectedPost), /changed/);
  assert.equal(storage.getItem(key), changed);
  storage.removeItem(key);
  await assert.rejects(postPending(storage, attempt, unexpectedPost), /changed/);
});

test('a matching receipt cannot clear a request replaced while the POST is in flight', async () => {
  const storage = session();
  const {attempt} = prepareRequest(storage, payload, () => 'a');
  const key = storage.key(0);
  const changed = JSON.stringify({...attempt.request, label: 'Changed'});
  const result = await postPending(storage, attempt, async () => {
    storage.setItem(key, changed);
    return {status: 201, body: {booking: receipt}};
  });
  assert.equal(result.removed, false);
  assert.equal(storage.getItem(key), changed);
});
