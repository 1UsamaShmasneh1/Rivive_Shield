import React, {useEffect, useRef, useState} from 'react';
import {createRoot} from 'react-dom/client';
import {BookingList} from './booking.mjs';
import {makeRequest, pendingRequests, postPending, prepareRequest} from './request.mjs';
import {bookingTime, isCanonicalUtc, localTimeChoices} from './time.mjs';

async function call(path, options = {}) {
  const response = await fetch(path, {cache: 'no-store', redirect: 'error', ...options});
  const body = await response.json();
  if (!response.ok) {
    const code = body?.error?.code;
    const error = new Error(code ?? 'HTTP ' + response.status);
    error.code = code;
    error.status = response.status;
    throw error;
  }
  return {body, status: response.status};
}

function LocalTimeInput({label, name, offsetName}) {
  const [local, setLocal] = useState('');
  const choices = localTimeChoices(local);
  return <>
    <label>{label} local
      <input name={name} type="datetime-local" required onChange={event => setLocal(event.target.value)} />
    </label>
    {choices.length > 1 && <label>{label} time occurs twice. Choose an occurrence.
      <select key={local} name={offsetName} defaultValue="" required>
        <option value="" disabled>Choose a UTC offset</option>
        {choices.map(({offset}, index) =>
          <option key={offset} value={offset}>{index === 0 ? 'First' : 'Second'} (UTC{offset})</option>)}
      </select>
    </label>}
  </>;
}

function App() {
  const [data, setData] = useState({rooms: [], bookings: []});
  const [pending, setPending] = useState([]);
  const [storageBlocked, setStorageBlocked] = useState(false);
  const [message, setMessage] = useState('');
  const [error, setError] = useState('');
  const [listMessage, setListMessage] = useState('Loading bookings.');
  const [busy, setBusy] = useState(false);
  const active = useRef(false);
  const zone = Intl.DateTimeFormat().resolvedOptions().timeZone;

  async function reload() {
    const [roomsResult, bookingsResult] = await Promise.all([call('/api/rooms'), call('/api/bookings')]);
    const {rooms} = roomsResult.body;
    const {bookings} = bookingsResult.body;
    if (!Array.isArray(rooms) || !rooms.every(room =>
      typeof room?.id === 'string' && typeof room.name === 'string') ||
      !Array.isArray(bookings) || !bookings.every(booking =>
        typeof booking?.id === 'string' && typeof booking.label === 'string' &&
        isCanonicalUtc(booking.startsAt) && isCanonicalUtc(booking.endsAt))) {
      throw new Error('Invalid booking list.');
    }
    setData({rooms, bookings});
    setListMessage('');
  }

  useEffect(() => {
    try {
      const {attempts, hasUnreadable} = pendingRequests(window.sessionStorage);
      setPending(attempts);
      setStorageBlocked(hasUnreadable);
    } catch {
      setStorageBlocked(true);
    }
    reload().catch(() => setListMessage('Could not load bookings. Check the local server and reload.'));
  }, []);

  async function send(attempt) {
    if (active.current) return;
    active.current = true;
    setBusy(true);
    setMessage('');
    setError('');
    try {
      const {status, removed} = await postPending(window.sessionStorage, attempt, call);
      setMessage(status === 201 ? 'Booking created.' : 'Existing booking confirmed.');
      if (removed) {
        setPending(previous => previous.filter(saved => saved !== attempt));
      } else {
        setError('Booking confirmed, but the saved request could not be cleared from this tab.');
      }
      try {
        await reload();
      } catch {
        setListMessage('Booking confirmed, but the list could not refresh. Reload the page.');
      }
    } catch (err) {
      if (err.status === 409 && err.code === 'BOOKING_OVERLAP') {
        setError('This room is already booked for that time. Choose a different room or time.');
      } else if (err.status === 409 && err.code === 'REQUEST_ID_CONFLICT') {
        setError('This request ID already belongs to a different booking. Check the schedule.');
      } else if (err.status === 400 && err.code === 'INVALID_REQUEST') {
        setError('The server rejected the booking details. Check the times and label.');
      } else if (err.status === 500 && err.code === 'RESPONSE_SERIALIZATION_FAILED') {
        setError('Booking stored, but its receipt could not be prepared. Retry the saved request to retrieve it.');
      } else if (err.status === 503 && err.code === 'WRITE_OUTCOME_UNCERTAIN') {
        setError('The server could not confirm whether this booking was saved. Use Retry on the saved request.');
      } else {
        setError('Booking was not confirmed. ' + err.message);
      }
    } finally {
      active.current = false;
      setBusy(false);
    }
  }

  function submit(event) {
    event.preventDefault();
    if (active.current) return;
    setError('');
    setMessage('');
    let payload;
    try {
      payload = makeRequest(Object.fromEntries(new FormData(event.currentTarget)));
    } catch (err) {
      setError(err.message);
      return;
    }
    try {
      const {attempt, isNew} = prepareRequest(window.sessionStorage, payload);
      if (!isNew) {
        setMessage('This booking already has a saved request. Use Retry below.');
        return;
      }
      setPending(previous => [...previous, attempt]);
      void send(attempt);
    } catch {
      setError('Could not save the request in this tab. No booking was sent.');
    }
  }

  return <main>
    <h1>Book a study room</h1>
    <p>Enter times in {zone}.</p>
    <form onSubmit={submit}>
      <fieldset disabled={busy || storageBlocked || !data.rooms.length}>
        <label>Room<select name="roomId" required>{data.rooms.map(room =>
          <option key={room.id} value={room.id}>{room.name}</option>)}</select></label>
        <LocalTimeInput label="Start" name="startsAt" offsetName="startOffset" />
        <LocalTimeInput label="End" name="endsAt" offsetName="endOffset" />
        <label>Booking label<input name="label" required /></label>
        <button type="submit">Create booking</button>
      </fieldset>
    </form>
    <p role="status">{busy && !message ? 'Sending booking request.' : message}</p>
    {storageBlocked && <p role="alert">
      Some saved requests could not be read. New bookings are paused to prevent duplicates.
      Check the schedule and this tab’s session storage before reloading.
    </p>}
    {error && <p role="alert">{error}</p>}
    {pending.length > 0 && <section aria-labelledby="pending-title">
      <h2 id="pending-title">Saved requests awaiting a receipt</h2>
      <ul>{pending.map(attempt => {
        const {request} = attempt;
        return <li key={request.requestId}>
          <strong>{request.label}</strong> · {request.roomId} · {bookingTime(request.startsAt, zone)} to {bookingTime(request.endsAt, zone)}{' '}
          <button type="button" disabled={busy} onClick={() => send(attempt)}>Retry</button>
        </li>;
      })}</ul>
    </section>}
    {listMessage && <p role="status">{listMessage}</p>}
    <BookingList bookings={data.bookings} zone={zone}/>
  </main>;
}
createRoot(document.getElementById('app')).render(<App/>);
