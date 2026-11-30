/*!
 * nxt-three.js — streaming multiresolution NXT/NXS meshes for three.js (r124+)
 * Adds THREE.NXTObject, THREE.NXTLoader and THREE.loadNXT. Single self-contained file: the corto
 * geometry decoder (MIT, CNR-ISTI) is embedded and runs in web workers; JPEG node textures are decoded
 * by the browser. No renderer internals are touched: NXTObject is a THREE.LOD whose update(camera)
 * selects which node meshes (regular THREE.Mesh children) are visible.
 * Part of CNXT (https://github.com/WebODM/CNXT), based on Nexus (https://github.com/cnr-isti-vclab/nexus).
 * Licensed under the GNU AGPLv3.
 */
(function (root, factory) {
    if (typeof define === 'function' && define.amd) define(['three'], factory);
    else if (typeof module === 'object' && module.exports) module.exports = factory(require('three'));
    else factory(root.THREE);
}(typeof self !== 'undefined' ? self : this, function (THREE) {
'use strict';
if (!THREE) throw new Error('nxt-three.js: THREE is not available');

const PADDING = 256;
const MAGIC_NXT = 0x4E787420, MAGIC_NXS = 0x4E787320;
const FLAG_MECO = 0x2, FLAG_CORTO = 0x4, FLAG_DEEPZOOM = 0x8;
const NO_TEX = 0xffffffff;
const ATTR_SIZE = [0, 1, 1, 2, 2, 4, 4, 4, 8];
