const s = new WebSocket(`ws://127.0.0.1:${new URL(location).searchParams.get('port')}/quiet-worker-socket`);
s.onopen = () => postMessage('opened');
s.onerror = () => postMessage('refused');
