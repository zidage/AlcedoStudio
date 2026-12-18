// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: Apache-2.0
//
// LibraryTileLayer: one quad for each photo tile. The quad covers the drawn rectangle of the
// tile; the other attributes are in tile coordinates (the tile at its layout size, so a tile that
// a transition scales scales as a whole). library_tile.frag draws the parts of the tile.

#version 440

layout(location = 0) in vec4 qt_Vertex;
// xy: the point in tile coordinates; zw: the tile size.
layout(location = 1) in vec4 localSize;
// The photo well: x, y, width, height in tile coordinates.
layout(location = 2) in vec4 well;
// The painted photo: x, y, width, height in tile coordinates.
layout(location = 3) in vec4 photo;
// The texture coordinates of the painted photo: left, top, right, bottom.
layout(location = 4) in vec4 uvRect;
// x: state bits (LibraryTileLayer kTile*), y: opacity of the tile.
layout(location = 5) in vec4 state;

layout(location = 0) out vec4 vLocalSize;
layout(location = 1) out vec4 vWell;
layout(location = 2) out vec4 vPhoto;
layout(location = 3) out vec4 vUv;
layout(location = 4) flat out vec4 vState;

layout(std140, binding = 0) uniform buf {
    mat4  qt_Matrix;
    float qt_Opacity;
    float cardRadius;
    float wellRadius;
    float wellBorderWidth;
    float photoRadius;
    float photoInset;
    float outlineWidth;
    float badgeSize;
    float trashSize;
    float missingSize;
    float markSize;
    float dotSize;
    float dotMargin;
    float wavePhase;
    float waveAnimated;
    float deleteSaturation;
    vec4  cardColor;
    vec4  cardHoverColor;
    vec4  wellColor;
    vec4  wellBorderColor;
    vec4  outlineColor;
    vec4  focusColor;
    vec4  scrimColor;
    vec4  badgeColor;
    vec4  badgeBorderColor;
    vec4  iconColor;
    vec4  mutedIconColor;
    vec4  dangerColor;
    vec4  dangerTintColor;
    vec4  markTileColor;
    vec4  markWaveColor;
    vec4  trashUv;
    vec4  missingUv;
};

out gl_PerVertex { vec4 gl_Position; };

void main() {
    vLocalSize  = localSize;
    vWell       = well;
    vPhoto      = photo;
    vUv         = uvRect;
    vState      = state;
    gl_Position = qt_Matrix * vec4(qt_Vertex.xy, 0.0, 1.0);
}
