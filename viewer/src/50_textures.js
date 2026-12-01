// ---------------------------------------------------------------- textures

function applyColorSpace(texture, srgb) {
    if ('colorSpace' in texture && THREE.SRGBColorSpace) texture.colorSpace = srgb ? THREE.SRGBColorSpace : THREE.LinearSRGBColorSpace;
    else if ('encoding' in texture && THREE.sRGBEncoding !== undefined) texture.encoding = srgb ? THREE.sRGBEncoding : THREE.LinearEncoding;
}

// JPEG (or any browser-decodable blob) -> texture.
function makeImageTexture(blob, srgb) {
    const finish = (image) => {
        const tex = new THREE.Texture(image);
        tex.minFilter = THREE.LinearMipmapLinearFilter;
        tex.magFilter = THREE.LinearFilter;
        tex.wrapS = tex.wrapT = THREE.ClampToEdgeWrapping;
        tex.generateMipmaps = true;
        tex.flipY = false;
        applyColorSpace(tex, srgb);
        tex.needsUpdate = true;
        return tex;
    };
    if (typeof createImageBitmap !== 'undefined') {
        return createImageBitmap(blob, { imageOrientation: 'none' }).then(finish).catch(() => createImageBitmap(blob).then(finish));
    }
    return new Promise((resolve, reject) => {
        const url = URL.createObjectURL(blob);
        const img = new Image();
        img.onload = () => { URL.revokeObjectURL(url); resolve(finish(img)); };
        img.onerror = () => { URL.revokeObjectURL(url); reject(new Error('image decode failed')); };
        img.src = url;
    });
}
