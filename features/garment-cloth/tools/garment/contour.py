"""Universal look and contour geometry measures on posed triangle soups.

Pure geometry: no game, no lab, no model files, no names. A game supplies its own camera (`View`), clips, and catalog
on top of these primitives."""
import numpy as np
from scipy.spatial import cKDTree

YAWS = tuple(range(0, 360, 45))

# Scene classes for contour visibility; garment pieces follow as CLOTH + piece index.
BODY, LEG, CLOTH, OCCLUDER = 0, 1, 2, 3
NO_TRIANGLES = np.zeros((0, 3, 3))


class View:
    """A perspective camera and an optional HUD exclusion rectangle in framebuffer pixels (origin top left, world +Y up)."""

    def __init__(self, eye, target, fov_y_deg, width, height, panel=(0.0, 0.0, 0.0, 0.0)):
        self.eye, self.target = np.asarray(eye, float), np.asarray(target, float)
        self.fov_y_deg, self.width, self.height = float(fov_y_deg), int(width), int(height)
        self.panel = np.asarray(panel, float)
        forward = self.target - self.eye
        self.forward = forward / np.linalg.norm(forward)
        right = np.cross(self.forward, [0.0, 1.0, 0.0])
        self.right = right / np.linalg.norm(right)
        self.up = np.cross(self.right, self.forward)
        self.focal = self.height / (2 * np.tan(np.deg2rad(self.fov_y_deg / 2)))

    @classmethod
    def from_lab(cls, view, panel_px):
        return cls(view["eye"], view["target"], view["fov_y_deg"], view["width_px"], view["height_px"], panel_px)

    def as_dict(self):
        return dict(view=dict(eye=self.eye.tolist(), target=self.target.tolist(), fov_y_deg=self.fov_y_deg,
                              width_px=self.width, height_px=self.height), panel_px=self.panel.tolist())

    def project(self, points):
        """Pixel x, pixel y (down) and depth along the view axis in m."""
        rel = points - self.eye
        z = rel @ self.forward
        return np.stack([self.width / 2 + self.focal * (rel @ self.right) / z,
                         self.height / 2 - self.focal * (rel @ self.up) / z, z], axis=-1)

    def turned(self, yaw):
        """The same camera turned about world +Y through the origin by yaw degrees."""
        a = -np.deg2rad(yaw)
        turn = np.array([[np.cos(a), 0, np.sin(a)], [0, 1, 0], [-np.sin(a), 0, np.cos(a)]])
        return View(turn @ self.eye, turn @ self.target, self.fov_y_deg, self.width, self.height, self.panel)

    def visible(self, xy):
        x0, y0, x1, y1 = self.panel
        inside = (xy[:, 0] > 0) & (xy[:, 0] < self.width) & (xy[:, 1] > 0) & (xy[:, 1] < self.height)
        under_panel = (xy[:, 0] >= x0) & (xy[:, 0] < x1) & (xy[:, 1] >= y0) & (xy[:, 1] < y1)
        return inside & ~under_panel

    def raster(self, step):
        """Centres of every step-th pixel that the exclusion rectangle does not cover."""
        ys, xs = np.mgrid[step // 2:self.height:step, step // 2:self.width:step]
        xy = np.column_stack([xs.ravel(), ys.ravel()]).astype(float) + 0.5
        return xy[self.visible(xy)]


def yaw_views(base, yaws=YAWS):
    return {yaw: base.turned(yaw) for yaw in yaws}


def depths(projected, groups, xy, count=None):
    """Depth of the frontmost front-facing triangle of each group on each exact screen ray (inf where none)."""
    count = int(groups.max()) + 1 if count is None else count
    depth = np.full((len(xy), count), np.inf)
    if not len(xy) or not len(projected):
        return depth
    a, b, c = projected[:, :, :2].transpose(1, 0, 2)
    ab, ac = b - a, c - a
    det = ab[:, 0] * ac[:, 1] - ab[:, 1] * ac[:, 0]
    valid = np.flatnonzero((det < -1e-7) & (projected[:, :, 2].min(axis=1) > 0.1))
    tri = projected[valid, :, :2]
    center = tri.mean(axis=1)
    radius = np.linalg.norm(tri - center[:, None], axis=2).max(axis=1)
    neighbors = cKDTree(xy).query_ball_point(center, radius)
    face = np.repeat(valid, [len(row) for row in neighbors])
    if not len(face):
        return depth
    ray = np.concatenate(neighbors).astype(int)
    delta = xy[ray] - a[face]
    u = (delta[:, 0] * ac[face, 1] - delta[:, 1] * ac[face, 0]) / det[face]
    v = (ab[face, 0] * delta[:, 1] - ab[face, 1] * delta[:, 0]) / det[face]
    hit = (u >= 0) & (v >= 0) & (u + v <= 1)
    f, r, u, v = face[hit], ray[hit], u[hit], v[hit]
    z = 1 / ((1 - u - v) / projected[f, 0, 2] + u / projected[f, 1, 2] + v / projected[f, 2, 2])
    np.minimum.at(depth, (r, groups[f]), z)
    return depth


def contour(tri, groups, start, end, view, labels=None):
    """Visible length of the crossing curves where the leg comes out in front of the cloth, from one view."""
    length = np.linalg.norm(end - start, axis=1)
    # Short subsegments keep a partially hidden curve from being classified by one distant midpoint.
    steps = np.maximum(1, np.ceil(length / 0.006).astype(int))
    index = np.repeat(np.arange(len(length)), steps)
    t = (np.arange(len(index)) - np.repeat(np.cumsum(steps) - steps, steps) + 0.5) / steps[index]
    p = view.project(start[index] + t[:, None] * (end[index] - start[index]))
    tangent = view.project(end)[:, :2] - view.project(start)[:, :2]
    normal = tangent[:, [1, 0]] * [-1, 1]
    normal /= np.maximum(1e-10, np.linalg.norm(normal, axis=1, keepdims=True))
    xy = p[:, :2]
    d, left, right = np.split(depths(view.project(tri), groups,
                                     np.concatenate((xy, xy + 1.5 * normal[index], xy - 1.5 * normal[index])),
                                     OCCLUDER + 1), 3)
    length_mm = length[index] * 1000 / steps[index]
    visible = (abs(d.min(axis=1) - p[:, 2]) < 0.0005) & view.visible(xy)

    def leg_front(side):
        return (np.argmin(side, axis=1) == LEG) & np.isfinite(side[:, CLOTH]) & (side[:, LEG] + 0.00015 < side[:, CLOTH])

    def cloth_front(side):
        return np.isfinite(side[:, CLOTH]) & (np.argmin(side, axis=1) == CLOTH)

    exposed = visible & ((leg_front(left) & cloth_front(right)) | (leg_front(right) & cloth_front(left)))
    length_px = np.linalg.norm(tangent, axis=1)[index] / steps[index]
    result = {"curve_mm": round(float(length_mm.sum()), 1), "visible_mm": round(float(length_mm[visible].sum()), 1),
              "body_in_front_mm": round(float(length_mm[exposed].sum()), 1),
              "body_contour_screen_px": round(float(length_px[exposed].sum()), 1)}
    if labels is not None:
        totals = {}
        for pair, px in zip(labels[index[exposed]], length_px[exposed]):
            totals[tuple(pair)] = totals.get(tuple(pair), 0.0) + px
        result["contacts"] = [dict(piece=piece, body_joint=joint, contour_px=round(float(px), 2))
                              for (piece, joint), px in sorted(totals.items(), key=lambda item: -item[1])]
    return result, xy[exposed if exposed.any() else visible]


def worst_view(tri, groups, start, end, views, labels=None):
    """The yaw with the longest visible leg contour, its result, and every yaw's result. views: yaw -> View."""
    views = {yaw: contour(tri, groups, start, end, view, labels)[0] for yaw, view in views.items()}
    yaw = max(views, key=lambda y: views[y]["body_contour_screen_px"])
    return yaw, views[yaw], views


def interior_edges(rest, faces):
    """Face pairs across each edge shared by exactly two faces once coincident vertices are welded."""
    _, weld = np.unique(np.round(rest, 6), axis=0, return_inverse=True)
    weld = weld.ravel()
    wf = weld[faces]
    head = wf.reshape(-1)
    tail = np.roll(wf, -1, axis=1).reshape(-1)
    owner = np.repeat(np.arange(len(faces)), 3)
    corner = np.tile(np.arange(3), len(faces))
    key = np.sort(np.column_stack((head, tail)), axis=1)
    order = np.lexsort((key[:, 1], key[:, 0]))
    key = key[order]
    start = np.r_[0, np.flatnonzero((key[1:] != key[:-1]).any(axis=1)) + 1]
    count = np.diff(np.r_[start, len(key)])
    pair = start[count == 2]
    first, second = order[pair], order[pair + 1]
    edge = np.column_stack((faces[owner[first], corner[first]], faces[owner[first], (corner[first] + 1) % 3]))
    return owner[first], owner[second], edge


def signed_dihedral(points, faces, fa, fb, edge):
    """Bend angle across each interior edge in radians, signed by the winding of the first face."""
    n = np.cross(points[faces[:, 1]] - points[faces[:, 0]], points[faces[:, 2]] - points[faces[:, 0]])
    n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-15)
    axis = points[edge[:, 1]] - points[edge[:, 0]]
    axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-15)
    return np.arctan2(np.einsum("ij,ij->i", np.cross(n[fa], n[fb]), axis), np.einsum("ij,ij->i", n[fa], n[fb]))


class Bends:
    """Interior edges of one render surface in its rest pose, for measuring how far a pose bends them."""

    def __init__(self, rest, faces):
        area = np.linalg.norm(np.cross(rest[faces[:, 1]] - rest[faces[:, 0]], rest[faces[:, 2]] - rest[faces[:, 0]]), axis=1)
        self.faces = faces
        fa, fb, edge = interior_edges(rest, faces)
        keep = (area[fa] > 1e-9) & (area[fb] > 1e-9)
        self.fa, self.fb, self.edge = fa[keep], fb[keep], edge[keep]
        self.length = np.linalg.norm(rest[self.edge[:, 1]] - rest[self.edge[:, 0]], axis=1)
        self.rest = signed_dihedral(rest, faces, self.fa, self.fb, self.edge)

    def turn_deg(self, posed):
        turn = signed_dihedral(posed, self.faces, self.fa, self.fb, self.edge) - self.rest
        return np.degrees((turn + np.pi) % (2 * np.pi) - np.pi)

    def excess_deg(self, drawn, skinned):
        """How much more each edge bends in the drawn garment than skinning bends it."""
        return np.maximum(0.0, np.abs(self.turn_deg(drawn)) - np.abs(self.turn_deg(skinned)))


def lumps(excess_deg, length, threshold_deg=15.0):
    """Length in m of edges bent past threshold beyond the pose, and the largest excess bend in degrees."""
    if not len(excess_deg):
        return None
    return [round(float(length[excess_deg > threshold_deg].sum()), 3), round(float(excess_deg.max()), 1)]


def stretch(rest, posed, faces):
    """Per triangle: longest posed edge over longest rest edge, posed area over rest area, and measurable mask."""
    def longest(p):
        return np.max([np.linalg.norm(p[faces[:, k]] - p[faces[:, (k + 1) % 3]], axis=1) for k in range(3)], axis=0)

    def area(p):
        return np.linalg.norm(np.cross(p[faces[:, 1]] - p[faces[:, 0]], p[faces[:, 2]] - p[faces[:, 0]]), axis=1) / 2

    rest_long, rest_area = longest(rest), area(rest)
    valid = (rest_long > 1e-3) & (rest_area > 1e-8)
    return longest(posed) / np.maximum(rest_long, 1e-9), area(posed) / np.maximum(rest_area, 1e-12), valid


def distorted(rest, posed, faces, ratio):
    """Counts of measurable triangles stretched past ratio along their longest edge, or collapsed below 1/ratio^2 area."""
    growth, area, valid = stretch(rest, posed, faces)
    return int((valid & (growth > ratio)).sum()), int((valid & (area < 1 / ratio**2)).sum())


def layer_order(cloth, group, count, views, body=NO_TRIANGLES, *, step=3, eps=0.001, share=0.9, min_px=20):
    """Front-to-back order of garment groups in the bind pose."""
    ahead = np.zeros((count, count))
    tri = np.concatenate((cloth, body))
    groups = np.concatenate((group, np.full(len(body), count)))
    for view in views:
        d = depths(view.project(tri), groups, view.raster(step), count + 1)
        d, body_depth = d[:, :count], d[:, count:]
        seen = d < body_depth
        both = seen[:, :, None] & seen[:, None, :]
        ahead += (both & (d[:, :, None] + eps < d[:, None, :])).sum(axis=0)
    total = ahead + ahead.T
    return (ahead >= min_px) & (ahead >= share * np.maximum(total, 1))


def coverage_view(body, region, occluder, cloth, group, order, view, *, regions=2, step=3, eps=0.001):
    """Exposure of body regions and garment layer order seen from one view on a grid of every step-th pixel."""
    count = len(order)
    occ = regions + 1
    first = regions + 2
    parts = [t for t in (body, occluder, cloth) if len(t)]
    tri = np.concatenate(parts) if parts else np.zeros((0, 3, 3))
    groups = np.concatenate((region, np.full(len(occluder), occ), first + group)).astype(int)
    xy = view.raster(step)
    d = depths(view.project(tri), groups, xy, first + count)
    bare, drawn = d[:, :first], d[:, first:]
    front_bare = np.argmin(bare, axis=1)
    seen_bare = np.isfinite(bare).any(axis=1)
    cloth_front = drawn.min(axis=1, initial=np.inf)
    seen, shown = [], []
    for r in range(1, regions + 1):
        mask = seen_bare & (front_bare == r)
        seen.append(int(mask.sum()) * step * step)
        shown.append(int((mask & (bare[:, r] < cloth_front)).sum()) * step * step)
    flips = np.zeros(len(xy), bool)
    if count > 1:
        top = np.argmin(drawn, axis=1)
        body_front = bare.min(axis=1)
        visible = cloth_front < body_front
        for a, b in zip(*np.nonzero(order)):
            flips |= visible & (top == b) & (drawn[:, a] < body_front) & (drawn[:, a] > drawn[:, b] + eps)
    return dict(seen_px=seen, shown_px=shown, layer_px=int(flips.sum()) * step * step)


def exposure(pixels, standing, min_seen=0.25):
    """One frame's exposure of a region from [seen, shown] px per yaw, against the standing [seen, shown]."""
    seen, shown = np.asarray(pixels, float).T
    ref = np.asarray(standing, float)[:, 0]
    if ref.sum() <= 0:
        return dict(bare=None, share=None, worst=None)
    usable = (seen > 0) & (seen >= min_seen * ref)
    return dict(bare=round(float(shown.sum() / ref.sum()), 3),
                share=round(float(shown.sum() / seen.sum()), 3) if seen.sum() else None,
                worst=round(float((shown[usable] / seen[usable]).max()), 3) if usable.any() else None)
