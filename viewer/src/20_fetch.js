// ---------------------------------------------------------------- HTTP range requests

function fetchRange(url, start, end, signal, timing) {
    // end exclusive; returns ArrayBuffer of exactly [start, end). `url` may also be a Blob/File (local files).
    // timing (optional) receives `first`: the time the response headers arrived (HTTP only).
    if (typeof Blob !== 'undefined' && url instanceof Blob) {
        const slice = url.slice(start, Math.min(end, url.size));
        return slice.arrayBuffer ? slice.arrayBuffer() : new Promise((res, rej) => { const r = new FileReader(); r.onload = () => res(r.result); r.onerror = () => rej(r.error); r.readAsArrayBuffer(slice); });
    }
    const headers = { Range: 'bytes=' + start + '-' + (end - 1) };
    return fetch(url, { headers, signal, cache: 'default' }).then(r => {
        if (timing) timing.first = performance.now();
        if (r.status === 206) return r.arrayBuffer().then(b => b.byteLength > end - start ? b.slice(0, end - start) : b);
        if (r.status === 200) {
            // server ignored the Range header: only acceptable if the whole file was small
            return r.arrayBuffer().then(b => {
                if (b.byteLength >= end) return b.slice(start, end);
                if (start === 0) return b;
                throw new Error('server does not support HTTP range requests (' + url + ')');
            });
        }
        throw new Error('HTTP ' + r.status + ' fetching ' + url);
    });
}
