// Copyright 2026 Yurun Zi
// SPDX-License-Identifier: Apache-2.0
//
// LibraryTileLayer: one photo tile, back to front: the card (with the hover fill), the photo well
// and its border, the loading mark, the photo (with the desaturation of the Delete mark), the
// missing-source mark, the error mark, the Delete scrim and badge, and the selection or focus
// outline. Every shape is a rounded box with an antialiased edge one screen pixel wide. The
// output is premultiplied.

#version 440

layout(location = 0) in vec4 vLocalSize;
layout(location = 1) in vec4 vWell;
layout(location = 2) in vec4 vPhoto;
layout(location = 3) in vec4 vUv;
layout(location = 4) flat in vec4 vState;

layout(location = 0) out vec4 fragColor;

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

layout(binding = 1) uniform sampler2D photoTexture;
layout(binding = 2) uniform sampler2D iconTexture;

// State bits of vState.x (LibraryTileLayer kTile*).
const float kCard     = 1.0;
const float kHovered  = 2.0;
const float kSelected = 4.0;
const float kFocused  = 8.0;
const float kPhoto    = 16.0;
const float kLoading  = 32.0;
const float kMissing  = 64.0;
const float kError    = 128.0;
const float kDelete   = 256.0;

bool hasBit(float bits, float bit) {
    return mod(floor(bits / bit), 2.0) >= 1.0;
}

// Signed distance from p to a rounded box centred at the origin.
float roundedBox(vec2 p, vec2 halfSize, float radius) {
    radius  = clamp(radius, 0.0, min(halfSize.x, halfSize.y));
    vec2 q  = abs(p) - halfSize + vec2(radius);
    return min(max(q.x, q.y), 0.0) + length(max(q, vec2(0.0))) - radius;
}

// Signed distance from p to the rounded rectangle (x, y, width, height).
float rectDistance(vec2 p, vec4 rect, float radius) {
    vec2 halfSize = max(rect.zw * 0.5, vec2(0.0));
    return roundedBox(p - rect.xy - halfSize, halfSize, radius);
}

vec4 insetRect(vec4 rect, float inset) {
    return vec4(rect.xy + vec2(inset), max(rect.zw - vec2(2.0 * inset), vec2(0.0)));
}

float coverage(float distance, float aa) {
    return clamp(0.5 - distance / aa, 0.0, 1.0);
}

vec4 premultiplied(vec4 color, float amount) {
    float alpha = color.a * amount;
    return vec4(color.rgb * alpha, alpha);
}

vec4 over(vec4 below, vec4 above) {
    return above + below * (1.0 - above.a);
}

// Ring of width `width` inside the rounded rectangle.
float ring(vec2 p, vec4 rect, float radius, float width, float aa) {
    float outer = coverage(rectDistance(p, rect, radius), aa);
    float inner = coverage(rectDistance(p, insetRect(rect, width), max(radius - width, 0.0)), aa);
    return outer * (1.0 - inner);
}

// An icon of the icon texture (its alpha), `size` wide, centred at `center`, in `tint`.
vec4 icon(vec2 p, vec2 center, float size, vec4 uvRect, vec4 tint) {
    vec2 t = (p - center) / max(size, 1.0) + vec2(0.5);
    if (t.x < 0.0 || t.y < 0.0 || t.x > 1.0 || t.y > 1.0) {
        return vec4(0.0);
    }
    float alpha = textureLod(iconTexture, mix(uvRect.xy, uvRect.zw, t), 0.0).a;
    return premultiplied(tint, alpha);
}

// The 3 x 3 staggered grid loader (StaggeredGridMark.qml), `markSize` wide, centred at `center`.
vec4 loadingMark(vec2 p, vec2 center, float aa) {
    const float restLevel    = 0.15;
    const float scaleDepth   = 0.3;
    const float waveStrength = 0.85;
    const float travel       = 0.45;
    const float glow         = 0.4;

    vec2 q = p - center + vec2(markSize * 0.5);
    if (q.x < 0.0 || q.y < 0.0 || q.x > markSize || q.y > markSize) {
        return vec4(0.0);
    }
    float gap        = max(2.0, floor(markSize / 9.0 + 0.5));
    float tileRadius = max(1.0, floor(markSize / 18.0 + 0.5));
    float tile       = max((markSize - 2.0 * gap) / 3.0, 1.0);
    float pitch      = tile + gap;
    vec2  cell       = clamp(floor(q / pitch), vec2(0.0), vec2(2.0));
    vec2  local      = q - cell * pitch - vec2(tile * 0.5);

    float level = restLevel;
    if (waveAnimated > 0.5) {
        float start = (cell.x + cell.y) / 4.0 * travel;
        float t     = fract(wavePhase - start + 1.0);
        if (t < glow) {
            float crest = sin(3.14159265 * t / glow);
            level       = restLevel + (1.0 - restLevel) * crest * crest;
        }
    }
    float scale    = 1.0 - scaleDepth * (1.0 - level);
    float halfTile = tile * 0.5 * scale;
    float radius   = min(tileRadius * scale, halfTile);
    float cover    = coverage(roundedBox(local, vec2(halfTile), radius), aa);
    vec3  rgb      = mix(markTileColor.rgb, markWaveColor.rgb, waveStrength * level);
    float alpha    = cover * markTileColor.a;
    return vec4(rgb * alpha, alpha);
}

void main() {
    vec2  p     = vLocalSize.xy;
    vec2  size  = vLocalSize.zw;
    float bits  = vState.x;
    vec2  fw    = fwidth(p);
    float aa    = max(max(fw.x, fw.y), 0.0001);

    bool  card     = hasBit(bits, kCard);
    bool  photo    = hasBit(bits, kPhoto);
    bool  loading  = hasBit(bits, kLoading);
    bool  missing  = hasBit(bits, kMissing);
    bool  error    = hasBit(bits, kError);
    bool  deleted  = hasBit(bits, kDelete);
    vec4  cardRect = vec4(0.0, 0.0, size);
    vec2  wellMid  = vWell.xy + vWell.zw * 0.5;

    vec4 color = vec4(0.0);
    if (card) {
        vec4 fill = hasBit(bits, kHovered) ? cardHoverColor : cardColor;
        color     = over(color, premultiplied(fill, coverage(rectDistance(p, cardRect, cardRadius), aa)));
    }

    float wellCover = coverage(rectDistance(p, vWell, wellRadius), aa);
    color = over(color, premultiplied(wellColor, wellCover));
    if (wellBorderWidth > 0.0) {
        color = over(color, premultiplied(wellBorderColor, ring(p, vWell, wellRadius, wellBorderWidth, aa)));
    }

    if (!photo && loading) {
        color = over(color, loadingMark(p, wellMid, aa));
    }

    if (photo) {
        vec4  frame = insetRect(vWell, photoInset);
        float d     = max(rectDistance(p, frame, photoRadius), rectDistance(p, vPhoto, 0.0));
        float cover = coverage(d, aa);
        if (cover > 0.0) {
            vec2 t      = (p - vPhoto.xy) / max(vPhoto.zw, vec2(1.0));
            vec2 uv     = mix(vUv.xy, vUv.zw, t);
            vec2 texel  = vec2(0.5) / vec2(textureSize(photoTexture, 0));
            uv          = clamp(uv, min(vUv.xy, vUv.zw) + texel, max(vUv.xy, vUv.zw) - texel);
            vec4 pixel  = textureLod(photoTexture, uv, 0.0);
            vec3 rgb    = pixel.rgb;
            if (deleted) {
                float gray = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
                rgb        = mix(vec3(gray), rgb, 1.0 + deleteSaturation);
            }
            float alpha = pixel.a * cover;
            color       = over(color, vec4(rgb * alpha, alpha));
        }
    }

    if (!photo && !loading && missing) {
        color = over(color, icon(p, wellMid, missingSize, missingUv, mutedIconColor));
    } else if (!photo && !loading && error) {
        vec2  dotMid = vec2(vWell.x + vWell.z - dotMargin - dotSize * 0.5, vWell.y + dotMargin + dotSize * 0.5);
        vec4  dotBox = vec4(dotMid - vec2(dotSize * 0.5), vec2(dotSize));
        float dotCover = coverage(rectDistance(p, dotBox, dotSize * 0.5), aa);
        color = over(color, premultiplied(dangerTintColor, dotCover));
        color = over(color, premultiplied(dangerColor, ring(p, dotBox, dotSize * 0.5, 1.0, aa)));
    }

    if (deleted) {
        color = over(color, premultiplied(scrimColor, wellCover));
        vec4 badge = vec4(wellMid - vec2(badgeSize * 0.5), vec2(badgeSize));
        color = over(color, premultiplied(badgeColor, coverage(rectDistance(p, badge, badgeSize * 0.5), aa)));
        color = over(color, premultiplied(badgeBorderColor, ring(p, badge, badgeSize * 0.5, 1.0, aa)));
        color = over(color, icon(p, wellMid, trashSize, trashUv, iconColor));
    }

    if (hasBit(bits, kSelected)) {
        vec4  rect   = card ? cardRect : vWell;
        float radius = card ? cardRadius : wellRadius;
        color = over(color, premultiplied(outlineColor, ring(p, rect, radius, outlineWidth, aa)));
    } else if (hasBit(bits, kFocused)) {
        color = over(color, premultiplied(focusColor, ring(p, cardRect, cardRadius, 1.0, aa)));
    }

    fragColor = color * vState.y * qt_Opacity;
}
