export function toUtc(local) {
  const m=/^(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d)$/.exec(local);
  if (!m) throw new Error('Enter a valid local date and time.');
  const [,y,mo,d,h,min]=m.map(Number);
  const date=new Date(0);
  date.setFullYear(y,mo-1,d);
  date.setHours(h,min,0,0);
  const matches=t=>t.getFullYear()===y&&t.getMonth()===mo-1&&t.getDate()===d&&t.getHours()===h&&t.getMinutes()===min;
  if (!matches(date)) throw new Error('This local date or time does not exist.');
  for (const span of [-86400000,86400000]) {
    const shifted=new Date(+date+span);
    const delta=shifted.getTimezoneOffset()-date.getTimezoneOffset();
    if (delta&&matches(new Date(+date+delta*60000))) throw new Error('This local time is ambiguous. Choose another time.');
  }
  return date.toISOString();
}

export function makeRequest({roomId,startsAt,endsAt,label}) {
  if (!roomId||!label?.trim()) throw new Error('Choose a room and enter a label.');
  const start=toUtc(startsAt), end=toUtc(endsAt);
  if (start>=end) throw new Error('End must be after start.');
  return {roomId,startsAt:start,endsAt:end,label};
}

// Keep the exact key for the same payload across retries while this page is open.
export function requestTracker(newId) {
  const ids=new Map();
  return {
    forPayload(payload) {
      const key=JSON.stringify(payload);
      if (!ids.has(key)) ids.set(key,newId());
      return {requestId:ids.get(key),...payload};
    }
  };
}
