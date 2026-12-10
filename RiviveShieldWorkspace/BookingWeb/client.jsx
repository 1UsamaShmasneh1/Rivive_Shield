import React, {useEffect,useRef,useState} from 'react';
import {createRoot} from 'react-dom/client';
import {BookingList} from './booking.mjs';
import {makeRequest,requestTracker} from './request.mjs';

async function call(path, options={}) {
  const result=await fetch(path,{cache:'no-store',...options});
  const body=await result.json();
  if (!result.ok) throw new Error(body?.error?.code ?? 'HTTP '+result.status);
  return {body,status:result.status};
}
function App() {
  const [data,setData]=useState({rooms:[],bookings:[]});
  const [message,setMessage]=useState('Loading bookings.');
  const [error,setError]=useState('');
  const [busy,setBusy]=useState(false);
  const active=useRef(false);
  const tracker=useRef(requestTracker(()=>crypto.randomUUID()));
  const zone=Intl.DateTimeFormat().resolvedOptions().timeZone;
  async function reload() {
    const [{body:{rooms}},{body:{bookings}}]=await Promise.all([call('/api/rooms'),call('/api/bookings')]);
    if (!Array.isArray(rooms)||!Array.isArray(bookings)) throw new Error('Invalid response from booking server.');
    setData({rooms,bookings});
  }
  useEffect(()=>{reload().then(()=>setMessage('')).catch(()=>{setMessage('');setError('Could not load bookings. Check the local server and reload.');});},[]);
  async function submit(e) {
    e.preventDefault();
    if (active.current) return;
    setMessage('');setError('');
    let body;
    try { body=tracker.current.forPayload(makeRequest(Object.fromEntries(new FormData(e.currentTarget)))); }
    catch (e) { setError(e.message);return; }
    active.current=true;setBusy(true);
    try {
      const {status}=await call('/api/bookings',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
      setMessage(status===201?'Booking created.':'Existing booking confirmed.');
      try { await reload(); } catch { setError('Booking saved, but the list could not refresh. Reload the page.'); }
    } catch (e) {
      setError('Booking was not confirmed: '+e.message+'. If the result is uncertain, retry the same request without editing it.');
    } finally { active.current=false;setBusy(false); }
  }
  return <main><h1>Book a study room</h1><p>Enter times in {zone}.</p>
    <form onSubmit={submit}>
      <fieldset disabled={busy||!data.rooms.length}>
        <label>Room<select name="roomId" required>{data.rooms.map(room=><option key={room.id} value={room.id}>{room.name}</option>)}</select></label>
        <label>Start local<input name="startsAt" type="datetime-local" required /></label>
        <label>End local<input name="endsAt" type="datetime-local" required /></label>
        <label>Booking label<input name="label" required /></label>
        <button type="submit">Create booking</button>
      </fieldset>
    </form>
    <p role="status">{message}</p>{error&&<p role="alert">{error}</p>}
    <BookingList bookings={data.bookings} zone={zone}/>
  </main>;
}
createRoot(document.getElementById('app')).render(<App/>);
