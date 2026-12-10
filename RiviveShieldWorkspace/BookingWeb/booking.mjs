import {createElement as h} from "react";
import {bookingTime} from "./time.mjs";
export function BookingList({bookings,zone}) {
  const effectiveZone=zone ?? Intl.DateTimeFormat().resolvedOptions().timeZone;
  return h("section",{"aria-labelledby":"list-title"},
    h("h1",{id:"list-title"},"Booking schedule"),
    h("p",{"data-zone":effectiveZone},"Times shown in "+effectiveZone),
    bookings.length===0 ? h("p",null,"No bookings.") :
      h("ul",null,bookings.map(row=>h("li",{key:row.id},
        h("strong",null,row.label),h("p",null,
          h("time",{dateTime:row.startsAt},bookingTime(row.startsAt,zone)),
          " to ",h("time",{dateTime:row.endsAt},bookingTime(row.endsAt,zone)))))));
}