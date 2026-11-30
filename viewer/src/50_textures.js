// ---------------------------------------------------------------- textures

function applyColorSpace(texture, srgb) {
    if ('colorSpace' in texture && THREE.SRGBColorSpace) texture.colorSpace = srgb ? THREE.SRGBColorSpace : THREE.LinearSRGBColorSpace;
    else if ('encoding' in texture && THREE.sRGBEncoding !== undefined) texture.encoding = srgb ? THREE.sRGBEncoding : THREE.LinearEncoding;
}

// JPEG (or any browser-decodable blob) -> texture. `flip` for legacy Nexus files (v=0 at the bottom).
function makeImageTexture(blob, flip, srgb) {
    const finish = (image, flipY) => {
        const tex = new THREE.Texture(image);
        tex.minFilter = THREE.LinearMipmapLinearFilter;
        tex.magFilter = THREE.LinearFilter;
        tex.wrapS = tex.wrapT = THREE.ClampToEdgeWrapping;
        tex.generateMipmaps = true;
        tex.flipY = flipY;
        applyColorSpace(tex, srgb);
        tex.needsUpdate = true;
        return tex;
    };
    if (typeof createImageBitmap !== 'undefined') {
        const opts = flip ? { imageOrientation: 'flipY' } : { imageOrientation: 'none' };
        return createImageBitmap(blob, opts).then(bmp => finish(bmp, false)).catch(() => createImageBitmap(blob).then(bmp => finish(bmp, flip)));
    }
    return new Promise((resolve, reject) => {
        const url = URL.createObjectURL(blob);
        const img = new Image();
        img.onload = () => { URL.revokeObjectURL(url); resolve(finish(img, flip)); };
        img.onerror = () => { URL.revokeObjectURL(url); reject(new Error('image decode failed')); };
        img.src = url;
    });
}
