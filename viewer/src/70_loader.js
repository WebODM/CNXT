// ---------------------------------------------------------------- loader + exports

class NXTLoader {
    constructor(options) { this.options = options || {}; }
    setOptions(o) { Object.assign(this.options, o); return this; }
    setRenderer(r) { this.options.renderer = r; return this; }
    setMaterial(m) { this.options.material = m; return this; }
    // three.js-style: returns the object immediately; onLoad(object, metadata) fires when the header is parsed.
    load(url, onLoad, onProgress, onError) {
        const obj = new NXTObject(url, this.options);
        obj.ready.then(meta => { if (onLoad) onLoad(obj, meta); }, err => { if (onError) onError(err); });
        return obj;
    }
    loadAsync(url) { return loadNXT(url, this.options); }
}

function loadNXT(url, options) {
    const obj = new NXTObject(url, options);
    return obj.ready.then(() => obj);
}

THREE.NXTObject = NXTObject;
THREE.NXTObject.Traversal = Traversal;   // exposed for external scheduling strategies / tooling
THREE.NXTLoader = NXTLoader;
THREE.loadNXT = loadNXT;
THREE.NXT = { VERSION: '1.0.0', parseHeader, parseIndex, NXTObject, NXTLoader, loadNXT, internals: { WorkerPool, fetchRange, workerSourceUrl } };
return THREE.NXT;
}));
