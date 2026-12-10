import {test} from 'node:test';
import assert from 'node:assert/strict';
import {toUtc,makeRequest,requestTracker} from './request.mjs';
process.env.TZ='Asia/Jerusalem';
test('local booking is sent as canonical UTC',()=>assert.equal(toUtc('2026-12-21T11:00'),'2026-12-21T09:00:00.000Z'));
test('invalid date and DST gap are rejected',()=>{
  assert.throws(()=>toUtc('2026-02-29T11:00'));
  assert.throws(()=>toUtc('2026-03-27T02:30'),/does not exist/);
});
test('ambiguous DST time is rejected',()=>assert.throws(()=>toUtc('2026-10-25T01:30'),/ambiguous/));
test('end must follow start',()=>assert.throws(()=>makeRequest({roomId:'r',label:'Label',startsAt:'2026-12-21T12:00',endsAt:'2026-12-21T11:00'}),/after start/));
test('same payload keeps key even after editing then restoring',()=>{
  let ids=0;const tracker=requestTracker(()=>String(++ids));
  const a={roomId:'r',label:'A',startsAt:'x',endsAt:'y'};
  const b={...a,label:'B'};
  assert.equal(tracker.forPayload(a).requestId,'1');
  assert.equal(tracker.forPayload(b).requestId,'2');
  assert.equal(tracker.forPayload(a).requestId,'1');
});
