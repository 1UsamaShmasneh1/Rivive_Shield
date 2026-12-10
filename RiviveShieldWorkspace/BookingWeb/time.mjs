const utc=/^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\.\d{3}Z$/;
export function bookingTime(value, zone) {
  const date=new Date(value);
  if(typeof value!=="string" || !utc.test(value) || !Number.isFinite(date.getTime()) || date.toISOString()!==value)
    throw new TypeError("Invalid booking UTC timestamp");
  return new Intl.DateTimeFormat("en-GB",{
    year:"numeric", month:"2-digit", day:"2-digit", hour:"2-digit", minute:"2-digit",
    hourCycle:"h23", ...(zone===undefined?{}:{timeZone:zone})
  }).format(date);
}