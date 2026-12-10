import {test} from "node:test";
import assert from "node:assert/strict";
import {createElement as h} from "react";
import {renderToStaticMarkup} from "react-dom/server";
import {bookingTime} from "./time.mjs";
import {BookingList} from "./booking.mjs";
const startsAt="2026-12-21T09:00:00.000Z",endsAt="2026-12-21T10:00:00.000Z";
const row=Object.freeze({id:"tz-demo",label:"Synthetic booking",startsAt,endsAt});
test("same API timestamps are displayed in Jerusalem and UTC",()=>{
  const view=zone=>renderToStaticMarkup(h(BookingList,{bookings:[row],zone}));
  assert.match(view("Asia/Jerusalem"),/>21\/12\/2026, 11:00<\/time>/);
  assert.match(view("UTC"),/>21\/12\/2026, 09:00<\/time>/);
  for(const zone of ["Asia/Jerusalem","UTC"]){
    const s=view(zone);
    assert.ok(s.includes('dateTime="'+startsAt+'"')||s.includes('datetime="'+startsAt+'"'));
    assert.ok(s.includes('dateTime="'+endsAt+'"')||s.includes('datetime="'+endsAt+'"'));
  }
  assert.equal(row.startsAt,startsAt);
});
test("date rollover is reflected without changing UTC on the wire",()=>{
  assert.equal(bookingTime("2026-12-21T23:30:00.000Z","Asia/Jerusalem"),"22/12/2026, 01:30");
});
test("invalid and noncanonical dates fail closed",()=>{
  for(const s of ["2026-02-30T09:00:00.000Z", "2026-12-21T09:00:00+00:00", "", undefined])
    assert.throws(()=>bookingTime(s,"UTC"));
});