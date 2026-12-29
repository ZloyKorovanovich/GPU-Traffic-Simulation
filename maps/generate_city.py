"""Convert NYC's LION street centerlines to Traffic's cubic spline map."""

from argparse import ArgumentParser
from collections import defaultdict
from dataclasses import dataclass, replace
import json
from heapq import heappop, heappush
from itertools import combinations, count
from math import cos, hypot, radians, sqrt
from pathlib import Path
from urllib.parse import urlencode
from urllib.request import urlopen


SOURCE = "https://services5.arcgis.com/GfwWNkhOj9bNBqoJ/ArcGIS/rest/services/LION/FeatureServer/0"
WEST, SOUTH, EAST, NORTH = 971000, 190000, 1010000, 204500
METRES_PER_FOOT = 1200 / 3937
LANE_WIDTH = 3.2
COMPACT_LINK_LENGTH = 8.0
SHORT_LINK_LENGTH = 3.5
MAX_ARM_ALIGNMENT = cos(radians(18))
OPPOSITE_HEADING = -cos(radians(30))
TURN_CLEARANCE = 2.65  # Vehicle width plus the margin in collision.c.


@dataclass(frozen=True)
class Point:
    x: float
    y: float

    def __add__(self, other):
        return Point(self.x + other.x, self.y + other.y)

    def __sub__(self, other):
        return Point(self.x - other.x, self.y - other.y)

    def __mul__(self, factor):
        return Point(self.x * factor, self.y * factor)

    def length(self):
        return hypot(self.x, self.y)

    def unit(self):
        return self * (1 / self.length())

    def right(self):
        return Point(self.y, -self.x)

    def dot(self, other):
        return self.x * other.x + self.y * other.y


@dataclass(frozen=True)
class Road:
    segment: str
    start: tuple[str, str]
    end: tuple[str, str]
    points: tuple[Point, ...]
    speed: float
    major: bool
    offset: float


@dataclass(frozen=True)
class Lane:
    first_segment: str
    last_segment: str
    start: tuple[str, str]
    end: tuple[str, str]
    speed: float
    major: bool
    curves: tuple[tuple[Point, ...], ...]


def fetch_streets(bounds):
    fields = "SegmentID,NodeIDFrom,NodeIDTo,NodeLevelF,NodeLevelT,TrafDir,POSTED_SPEED,Number_Travel_Lanes"
    params = {
        "f": "json", "outFields": fields, "orderByFields": "OBJECTID", "resultRecordCount": 1000,
        "where": "(LBoro=1 OR RBoro=1) AND RB_Layer IN ('R','B') AND TrafDir IN ('A','T','W') AND Status='2'",
        "geometry": ",".join(map(str, bounds)), "geometryType": "esriGeometryEnvelope",
        "inSR": 2263, "outSR": 2263,
    }
    offset = 0
    while True:
        query = urlencode(dict(params, resultOffset=offset))
        with urlopen(f"{SOURCE}/query?{query}", timeout=45) as response:
            page = json.load(response)
        if "error" in page:
            raise ValueError(page["error"])
        yield from page["features"]
        if not page.get("exceededTransferLimit"):
            break
        offset += params["resultRecordCount"]


def line_distance(point, start, end):
    delta = end - start
    length_squared = delta.dot(delta)
    t = min(1, max(0, (point - start).dot(delta) / length_squared)) if length_squared else 0
    return (point - (start + delta * t)).length()


def simplify(points):
    # Keep surveyed bends that deviate more than one metre from their chord.
    if len(points) <= 2:
        return points
    distance, split = max((line_distance(p, points[0], points[-1]), i)
                          for i, p in enumerate(points[1:-1], 1))
    if distance <= 1:
        return [points[0], points[-1]]
    return simplify(points[:split + 1])[:-1] + simplify(points[split:])


def bezier(start, end, departure, arrival, handle):
    return start, start + departure * handle, end - arrival * handle, end


def curve_position(curve, t):
    a, b, c, d = curve
    u = 1 - t
    return a * (u ** 3) + b * (3 * u * u * t) + c * (3 * u * t * t) + d * (t ** 3)


def path_samples(curves, steps=8):
    return [curve_position(curve, i / steps) for curve in curves for i in range(steps)] + [curves[-1][-1]]


def path_length(curves):
    points = path_samples(curves)
    return sum((b - a).length() for a, b in zip(points, points[1:]))


def cross(a, b):
    return a.x * b.y - a.y * b.x


def curve_quality(curve):
    a, b, c = (last - first for first, last in zip(curve, curve[1:]))
    along = (curve[-1] - curve[0]).unit()
    points = path_samples((curve,), 32)
    backward = sum(max(0, (p - q).dot(along)) for p, q in zip(points, points[1:]))
    radius = float("inf")
    for i in range(33):
        t = i / 32
        u = 1 - t
        velocity = a * (3 * u * u) + b * (6 * u * t) + c * (3 * t * t)
        acceleration = (b - a) * (6 * u) + (c - b) * (6 * t)
        determinant = abs(cross(velocity, acceleration))
        speed = velocity.length()
        if speed < 0.001:
            return backward, 0
        if determinant > 1e-8:
            radius = min(radius, speed ** 3 / determinant)
    return backward, radius


def lane_curves(points, offset):
    headings = [(b - a).unit() for a, b in zip(points, points[1:])]
    tangents = [headings[0]]
    for first, second in zip(headings, headings[1:]):
        mid = first + second
        tangents.append(mid.unit() if mid.length() > 0.001 else second)
    tangents.append(headings[-1])
    knots = [p + t.right() * offset for p, t in zip(points, tangents)]
    return tuple(bezier(a, b, tangents[i], tangents[i + 1], (b - a).length() / 3)
                 for i, (a, b) in enumerate(zip(knots, knots[1:])))


def survey_roads(features, bounds):
    west, south, east, north = bounds
    origin = Point((west + east) / 2, (south + north) / 2)
    seen = set()
    for feature in sorted(features, key=lambda row: row["attributes"]["SegmentID"]):
        road = feature["attributes"]
        segment = road["SegmentID"]
        start = road["NodeIDFrom"], road["NodeLevelF"]
        end = road["NodeIDTo"], road["NodeLevelT"]
        paths = feature["geometry"]["paths"]
        if segment in seen or start == end or len(paths) != 1 or len(paths[0]) < 2:
            continue
        path = paths[0]
        if not all(west <= x <= east and south <= y <= north for x, y in path):
            continue
        points = tuple(simplify([(Point(x, y) - origin) * METRES_PER_FOOT for x, y in path]))
        if (points[-1] - points[0]).length() < 5:
            continue

        speed_mph = (road["POSTED_SPEED"] or "").strip()
        travel_lanes = (road["Number_Travel_Lanes"] or "").strip()
        speed = float(speed_mph) if speed_mph.isdigit() and int(speed_mph) > 0 else 25
        major = speed >= 30 or (travel_lanes.isdigit() and int(travel_lanes) >= 3)
        speed = min(speed * 0.44704, 40)
        direction = road["TrafDir"]
        offset = LANE_WIDTH / 2 if direction == "T" else 0
        seen.add(segment)
        if direction in {"W", "T"}:
            yield Road(segment, start, end, points, speed, major, offset)
        if direction in {"A", "T"}:
            yield Road(segment, end, start, points[::-1], speed, major, offset)


def continuous_roads(roads):
    arms, outgoing = defaultdict(set), defaultdict(list)
    for i, road in enumerate(roads):
        arms[road.start].add(road.segment)
        arms[road.end].add(road.segment)
        outgoing[road.start].append(i)

    # Survey subdivisions on the same road have no stop line or crossing.
    successor = {}
    for i, road in enumerate(roads):
        if len(arms[road.end]) != 2 or road.start[1] != road.end[1]:
            continue
        for j in outgoing[road.end]:
            following = roads[j]
            if (road.segment != following.segment and following.end[1] == road.end[1] and
                    (road.speed, road.major, road.offset) == (following.speed, following.major, following.offset) and
                    (road.points[-1] - following.points[0]).length() <= 0.5):
                successor[i] = j

    has_predecessor = set(successor.values())
    visited = set()
    for i, road in enumerate(roads):
        if i in has_predecessor:
            continue
        chain = [road]
        visited.add(i)
        while i in successor and successor[i] not in visited:
            i = successor[i]
            chain.append(roads[i])
            visited.add(i)
        if chain[0].start != chain[-1].end:
            yield chain
        else:
            for following in chain:
                yield [following]
    for i, road in enumerate(roads):
        if i not in visited:
            yield [road]


def road_lanes(features, bounds):
    for chain in continuous_roads(list(survey_roads(features, bounds))):
        first, last = chain[0], chain[-1]
        centerline = list(first.points)
        for road in chain[1:]:
            centerline[-1] = (centerline[-1] + road.points[0]) * 0.5
            centerline.extend(road.points[1:])

        # Keep enough room between knots for the endpoint trim and lane offsets.
        knots = [centerline[0]]
        for point in centerline[1:-1]:
            if (point - knots[-1]).length() >= 5 and (centerline[-1] - point).length() >= 5:
                knots.append(point)
        knots.append(centerline[-1])
        departure, arrival = knots[1] - knots[0], knots[-1] - knots[-2]
        if min(departure.length(), arrival.length()) < 1.2:
            continue
        knots[0] += departure.unit() * min(7, departure.length() * 0.28)
        knots[-1] -= arrival.unit() * min(7, arrival.length() * 0.28)
        curves = lane_curves(knots, first.offset)
        if all((curve[3] - curve[0]).length() >= 1.2 for curve in curves):
            yield Lane(first.segment, last.segment, first.start, last.end, first.speed, first.major, curves)


def junction_turn(incoming, outgoing, inside_crossing=False):
    if incoming.last_segment == outgoing.first_segment or incoming.start == outgoing.end:
        return None
    a, b = incoming.curves[-1], outgoing.curves[0]
    departure, arrival = (a[3] - a[2]).unit(), (b[1] - b[0]).unit()
    alignment = departure.dot(arrival)
    chord = b[0] - a[3]
    length = chord.length()
    if alignment < -0.85 or length < 1.2:
        return None
    speed = min(incoming.speed, outgoing.speed, 25 if alignment > 0.92 else 12 if alignment > 0.4 else 7.5)
    handle = length * (0.33 if alignment > 0.92 else 0.42)
    curve = bezier(a[3], b[0], departure, arrival, handle)
    alternatives = [curve]
    if alignment <= 0.92:
        # Fit each handle to its own approach to the tangent intersection.
        determinant = cross(departure, arrival)
        entry = cross(chord, arrival) / determinant
        exit = cross(departure, chord) / determinant
        if entry > 0 and exit > 0:
            half_cos = sqrt((1 + alignment) / 2)
            fraction = (4 / 3) * half_cos / (1 + half_cos)
            entry_handle = min(length * 0.65, max(length * 0.2, entry * fraction))
            exit_handle = min(length * 0.65, max(length * 0.2, exit * fraction))
            alternatives.append((a[3], a[3] + departure * entry_handle, b[0] - arrival * exit_handle, b[0]))

    # Keep regular turns compact and adjust the handles on skewed approaches.
    for candidate in alternatives:
        backward, radius = curve_quality(candidate)
        if backward <= 0.2 and radius >= 1.0:
            return speed, candidate
    best, quality = None, float("-inf")
    for entry in (0.28, 0.42, 0.56, 0.70):
        for exit in (0.28, 0.42, 0.56, 0.70):
            candidate = a[3], a[3] + departure * (length * entry), b[0] - arrival * (length * exit), b[0]
            backward, radius = curve_quality(candidate)
            score = min(radius, 5) - 2 * backward
            if backward <= 0.45 and radius >= 0.7 and score > quality:
                best, quality = candidate, score
    if best is not None:
        return min(speed, 5.0), best
    if inside_crossing:
        return min(speed, 5.0), curve
    return None


def fit_crossing(curves):
    """Fit one movement through a compact junction, preserving its entry and exit tangents."""
    points = path_samples(curves)
    start, end = points[0], points[-1]
    chord = end - start
    length = chord.length()
    if length < 1.2:
        return None
    departure = (curves[0][1] - start).unit()
    arrival = (end - curves[-1][2]).unit()
    aa = ab = bb = ay = by = 0
    distances = [0.0]
    for a, b in zip(points, points[1:]):
        distances.append(distances[-1] + (b - a).length())
    for point, distance in zip(points[1:-1], distances[1:-1]):
        t = distance / distances[-1]
        u = 1 - t
        entry_weight, exit_weight = 3 * u * u * t, 3 * u * t * t
        a = departure * entry_weight
        b = arrival * -exit_weight
        residual = point - start * (u ** 3 + entry_weight) - end * (t ** 3 + exit_weight)
        aa += a.dot(a)
        ab += a.dot(b)
        bb += b.dot(b)
        ay += a.dot(residual)
        by += b.dot(residual)
    determinant = aa * bb - ab * ab
    if determinant <= 1e-8:
        return None
    entry = min(length, max(length * 0.15, (ay * bb - by * ab) / determinant))
    exit = min(length, max(length * 0.15, (by * aa - ay * ab) / determinant))
    # Keep the new spline inside the corridor of the mapped movement.
    best, score = None, None
    scales = (0.3, 0.45, 0.6, 0.8, 0.85, 1, 1.15, 1.5, 1.75)
    for entry_scale in scales:
        for exit_scale in scales:
            candidate = start, start + departure * (entry * entry_scale), end - arrival * (exit * exit_scale), end
            backward, radius = curve_quality(candidate)
            if backward > 0.75 or radius < 0.7:
                continue
            fitted = path_samples((candidate,), 24)
            deviation = max(min(line_distance(p, a, b) for a, b in zip(reference, reference[1:]))
                            for samples, reference in ((fitted, points), (points, fitted)) for p in samples)
            # Within the mapped corridor, prefer room to steer before minimizing the fit error.
            cost = (-min(radius, LANE_WIDTH), deviation)
            if deviation <= 2.0 and (score is None or cost < score):
                best, score = candidate, cost
    return best


def crossing_routes(entry, lanes, turns, internal):
    """Find the shortest legal crossing from an entry to each reachable exit."""
    order = count()
    pending = [(0.0, next(order), entry, (), frozenset((lanes[entry].end,)))]
    visited, exits = set(), set()
    approach = lanes[entry].curves[-1]
    departure = (approach[3] - approach[2]).unit()
    while pending:
        length, _, i, path, nodes = heappop(pending)
        if path and i not in internal:
            receiving = lanes[i].curves[0]
            arrival = (receiving[1] - receiving[0]).unit()
            if (i not in exits and lanes[i].first_segment != lanes[entry].last_segment and
                    departure.dot(arrival) >= -0.85):
                exits.add(i)
                yield i, path
            continue
        if (i, nodes) in visited:
            continue
        visited.add((i, nodes))
        for j, (speed, curve) in turns[i].items():
            if j in internal and lanes[j].end in nodes:
                continue
            curves = (curve,) + (lanes[j].curves if j in internal else ())
            seen = nodes | {lanes[j].end} if j in internal else nodes
            heappush(pending, (length + path_length(curves), next(order), j, path + ((speed, curves),), seen))


def compact_junctions(lanes, turns, keep, arms, outgoing):
    neighbors, arrivals = defaultdict(set), defaultdict(list)
    lengths = {i: path_length(lanes[i].curves) for i in keep}
    feeders = []
    for i in keep:
        lane = lanes[i]
        for j, (_, curve) in turns[i].items():
            arrivals[j].append(curve)
        if lane.start[1] != lane.end[1] or lengths[i] >= COMPACT_LINK_LENGTH:
            continue
        degrees = len(arms[lane.start]), len(arms[lane.end])
        if min(degrees) > 2 and (max(degrees) > 4 or lengths[i] < SHORT_LINK_LENGTH):
            neighbors[lane.start].add(lane.end)
            neighbors[lane.end].add(lane.start)
        elif min(degrees) == 2 and max(degrees) > 2 and lengths[i] < SHORT_LINK_LENGTH:
            feeders.append(i)

    # Include sharp bends immediately outside a compact junction. Their true approach headings
    # distinguish a through movement from a reversal hidden by a divided roadbed's short link.
    for i in feeders:
        lane = lanes[i]
        if lane.end in neighbors:
            bends = arrivals[i]
        elif lane.start in neighbors:
            bends = [curve for _, curve in turns[i].values()]
        else:
            continue
        if any((curve[1] - curve[0]).unit().dot((curve[3] - curve[2]).unit()) < 0.4 for curve in bends):
            neighbors[lane.start].add(lane.end)
            neighbors[lane.end].add(lane.start)

    active = set(keep)
    visited, removed, roots, wide = set(), set(), {}, set()
    for start in sorted(neighbors):
        if start in visited:
            continue
        cluster = [start]
        visited.add(start)
        for node in cluster:
            for other in sorted(neighbors[node] - visited):
                visited.add(other)
                cluster.append(other)
        nodes = set(cluster)
        # Bound the crossing to a single group of nearby roadbed nodes.
        if len(cluster) > 4:
            continue
        internal = {i for i in keep if lanes[i].start in nodes and lanes[i].end in nodes}
        if not internal or max(lengths[i] for i in internal) >= COMPACT_LINK_LENGTH:
            continue
        mapped_corridor = all(lengths[i] < SHORT_LINK_LENGTH for i in internal)
        entries = [i for i in keep if lanes[i].end in nodes and i not in internal]
        includes_feeder = any(len(arms[node]) == 2 for node in cluster)
        local_turns = {}
        for i in (*entries, *sorted(internal)):
            local_turns[i] = turns[i].copy()
            if includes_feeder:
                # The mapped bends can guide a through path whose final spline is fitted to the whole crossing.
                for j in outgoing[lanes[i].end]:
                    if j in active and (i in internal or j in internal) and j not in local_turns[i]:
                        turn = junction_turn(lanes[i], lanes[j], inside_crossing=True)
                        if turn is not None:
                            local_turns[i][j] = turn
        merged = {}
        for i in entries:
            replacements = {}
            for j, path in crossing_routes(i, lanes, local_turns, internal):
                if len(path) == 1:
                    speed, (curve,) = path[0]
                else:
                    direct = junction_turn(lanes[i], lanes[j])
                    speed = min(speed for speed, _ in path)
                    if mapped_corridor or direct is None:
                        curve = fit_crossing(tuple(curve for _, curves in path for curve in curves))
                    else:
                        curve = None
                    if curve is None:
                        if direct is None:
                            continue
                        direct_speed, curve = direct
                        speed = min(speed, direct_speed)
                replacements[j] = speed, curve
            if 0 < len(replacements) <= 16:
                merged[i] = replacements
        if not entries or len(entries) != len(merged):
            continue
        for i, replacements in merged.items():
            turns[i] = replacements
        for i in internal:
            turns[i] = {}
        removed.update(internal)
        roots.update((node, start) for node in cluster)
        if not mapped_corridor:
            wide.add(start)
    return sorted(set(keep) - removed), roots, wide


def simplify_junction_arms(lanes, turns, keep, junctions):
    arms = defaultdict(lambda: defaultdict(list))
    for i in keep:
        lane = lanes[i]
        first, last = lane.curves[0], lane.curves[-1]
        start = junctions.get(lane.start, lane.start)
        end = junctions.get(lane.end, lane.end)
        arms[start][lane.first_segment].append((i, (first[1] - first[0]).unit()))
        arms[end][lane.last_segment].append((i, (last[2] - last[3]).unit()))

    removed = set()
    for node, segments in arms.items():
        if len(segments) < 3:
            continue
        headings = {segment: choices[0][1] for segment, choices in segments.items()}
        if len(segments) <= 4 and all(a.dot(b) <= MAX_ARM_ALIGNMENT for a, b in combinations(headings.values(), 2)):
            continue

        entries = {i: segment for segment, choices in segments.items() for i, _ in choices
                   if junctions.get(lanes[i].end, lanes[i].end) == node}
        exits = {i: segment for segment, choices in segments.items() for i, _ in choices
                 if junctions.get(lanes[i].start, lanes[i].start) == node}
        movements = [(a, exits[j]) for i, a in entries.items() for j in turns[i] if j in exits]
        reach = {segment: max(path_length(lanes[i].curves) for i, _ in choices)
                 for segment, choices in segments.items()}
        best, best_score = (), ()
        # Keep distinct approaches with usable connections, favoring through routes.
        for size in range(2, min(len(segments), 4) + 1):
            for choice in combinations(segments, size):
                if any(headings[a].dot(headings[b]) > MAX_ARM_ALIGNMENT for a, b in combinations(choice, 2)):
                    continue
                routes = [(a, b) for a, b in movements if a in choice and b in choice]
                covered = {segment for route in routes for segment in route}
                if len(covered) != size:
                    continue
                straight = sum(headings[a].dot(headings[b]) < -0.85 for a, b in routes)
                score = size, straight, len(routes), sum(reach[segment] for segment in choice)
                if score > best_score:
                    best, best_score = choice, score
        if best:
            removed.update(i for segment, choices in segments.items() if segment not in best for i, _ in choices)

    active = set(keep) - removed
    for i, moves in enumerate(turns):
        turns[i] = {j: turn for j, turn in moves.items() if j in active} if i in active else {}
    connected = largest_component(turns)
    keep = sorted(active & connected)
    for i in keep:
        turns[i] = {j: turn for j, turn in turns[i].items() if j in connected}
    return keep, len(removed)


def junction_center(axis_lines):
    # Intersect the approach axes in a least-squares sense when they are skewed.
    xx = xy = yy = x = y = 0.0
    origin = axis_lines[0][0]
    for point, heading in axis_lines:
        normal = heading.right()
        distance = (point - origin).dot(normal)
        xx += normal.x * normal.x
        xy += normal.x * normal.y
        yy += normal.y * normal.y
        x += normal.x * distance
        y += normal.y * distance
    determinant = xx * yy - xy * xy
    if determinant < 0.1:
        return None
    return origin + Point((yy * x - xy * y) / determinant, (xx * y - xy * x) / determinant)


def align_lane_port(lane, leaving, point, heading):
    curves = lane.curves if leaving else tuple(curve[::-1] for curve in reversed(lane.curves))
    origin = curves[0][0]
    if (point - origin).length() > 12:
        return None
    # Include the next curve when a short survey subdivision leaves too little room to realign.
    for i, curve in enumerate(curves):
        if i and (curve[0] - origin).length() > 25:
            break
        length = (curve[-1] - point).length()
        if length < 1.2:
            continue
        arrival = (curve[-1] - curve[-2]).unit()
        fitted = bezier(point, curve[-1], heading, arrival, length / 3)
        backward, radius = curve_quality(fitted)
        if backward <= 0.2 and radius >= 1.0:
            curves = (fitted,) + curves[i + 1:]
            return replace(lane, curves=curves if leaving else tuple(c[::-1] for c in reversed(curves)))
    return None


def align_junction_ports(lanes, turns, keep, junctions, wide):
    ports = defaultdict(lambda: defaultdict(list))
    for i in keep:
        lane = lanes[i]
        start = junctions.get(lane.start, lane.start)
        end = junctions.get(lane.end, lane.end)
        if start in wide:
            ports[start][lane.first_segment].append((i, True))
        if end in wide:
            ports[end][lane.last_segment].append((i, False))

    aligned = 0
    for arms in ports.values():
        if not 3 <= len(arms) <= 4:
            continue
        axis_lines, paths = [], []
        for arm in arms.values():
            curves = [lanes[i].curves[0] if leaving else lanes[i].curves[-1][::-1] for i, leaving in arm]
            axis = sum((curve[0] for curve in curves), Point(0, 0)) * (1 / len(curves))
            heading = (curves[0][1] - curves[0][0]).unit()
            axis_lines.append((axis, heading))
            paths.extend((i, leaving, heading, LANE_WIDTH / 2 if len(arm) == 2 else 0) for i, leaving in arm)
        center = junction_center(axis_lines)
        if center is None:
            continue

        updated = {}
        for i, leaving, heading, offset in paths:
            point = center + heading * 7 + heading.right() * (offset if leaving else -offset)
            lane = align_lane_port(lanes[i], leaving, point, heading)
            if lane is None:
                break
            updated[i] = lane
        else:
            movements = [(i, j, junction_turn(updated[i], updated[j]))
                         for i, leaving, *_ in paths if not leaving for j in turns[i]]
            if all(turn is not None for _, _, turn in movements):
                for i, lane in updated.items():
                    lanes[i] = lane
                for i, j, (speed, curve) in movements:
                    turns[i][j] = min(speed, turns[i][j][0]), curve
                aligned += 1
    return aligned


def largest_component(edges):
    # Kosaraju's algorithm finds the largest group of mutually reachable lanes.
    reverse = [[] for _ in edges]
    for start, targets in enumerate(edges):
        for end in targets:
            reverse[end].append(start)

    visited, order = set(), []
    for start in range(len(edges)):
        if start in visited:
            continue
        visited.add(start)
        stack = [(start, iter(edges[start]))]
        while stack:
            node, children = stack[-1]
            child = next(children, None)
            if child is None:
                order.append(node)
                stack.pop()
            elif child not in visited:
                visited.add(child)
                stack.append((child, iter(edges[child])))

    visited.clear()
    largest = []
    for start in reversed(order):
        if start in visited:
            continue
        component = [start]
        visited.add(start)
        for node in component:
            for previous in reverse[node]:
                if previous not in visited:
                    visited.add(previous)
                    component.append(previous)
        if len(component) > len(largest):
            largest = component
    return set(largest)


def separated_turns(a, b):
    # Match the 64 chords per turn in collision.c. If the closest point is
    # inside a chord, its nearest endpoint is at most half a chord away
    # along the tangent. Allow for that on both paths in squared distance.
    first, second = path_samples((a,), 64), path_samples((b,), 64)
    limit = TURN_CLEARANCE ** 2
    for path in (first, second):
        limit += max((p - q).length() for p, q in zip(path, path[1:])) ** 2 / 4
    return all((p.x - q.x) ** 2 + (p.y - q.y) ** 2 > limit for p in first for q in second)


def signal_phases(incoming, lanes, turns):
    headings = {}
    for i in incoming:
        curve = lanes[i].curves[-1]
        headings[i] = (curve[-1] - curve[-2]).unit()

    # Match the most nearly opposite arms first. The GPU still arbitrates
    # individual crossing turns and merges during the shared green.
    pairs = sorted((headings[i].dot(headings[j]), i, j) for i, j in combinations(incoming, 2))
    remaining = set(incoming)
    phases = []
    for alignment, i, j in pairs:
        if alignment > OPPOSITE_HEADING:
            break
        if i not in remaining or j not in remaining:
            continue
        if any(separated_turns(a, b) for _, a in turns[i].values() for _, b in turns[j].values()):
            phases.append((i, j))
            remaining.remove(i)
            remaining.remove(j)
    phases.extend((i,) for i in remaining)
    return sorted(phases)


def build_map(lanes):
    outgoing = defaultdict(list)
    for i, lane in enumerate(lanes):
        outgoing[lane.start].append(i)
    turns = [{} for _ in lanes]
    for i, lane in enumerate(lanes):
        for j in outgoing[lane.end]:
            turn = junction_turn(lane, lanes[j])
            if turn is not None:
                turns[i][j] = turn
    keep = sorted(largest_component(turns))
    if len(keep) < 2:
        raise ValueError("no connected street network in the selected area")
    kept = set(keep)
    arms = defaultdict(set)
    for i in keep:
        lane = lanes[i]
        arms[lane.start].add(lane.first_segment)
        arms[lane.end].add(lane.last_segment)
        turns[i] = {j: turn for j, turn in turns[i].items() if j in kept}
    keep, junctions, wide = compact_junctions(lanes, turns, keep, arms, outgoing)
    keep, removed = simplify_junction_arms(lanes, turns, keep, junctions)
    if len(keep) < 2:
        raise ValueError("junction simplification left no connected street network")
    aligned = align_junction_ports(lanes, turns, keep, junctions, wide)

    starts, ends, splines, links = {}, {}, [], []
    approaches, arms = defaultdict(list), defaultdict(set)
    for i in keep:
        lane = lanes[i]
        starts[i] = len(splines)
        for curve in lane.curves:
            if len(splines) > starts[i]:
                links.append((len(splines) - 1, len(splines)))
            splines.append(("lane", "-", lane.speed, curve))
        ends[i] = len(splines) - 1
        start = junctions.get(lane.start, lane.start)
        end = junctions.get(lane.end, lane.end)
        approaches[end].append(i)
        arms[start].add(lane.first_segment)
        arms[end].add(lane.last_segment)

    signals, signal_for = [], {}
    for node, incoming in approaches.items():
        # A one-way fork has no competing arrival to wait for.
        if len(arms[node]) >= 3 and len(incoming) >= 2:
            phases = signal_phases(incoming, lanes, turns)
            period = len(phases) * 15
            offset = int(node[0]) % period
            for phase, group in enumerate(phases):
                for i in group:
                    signal_for[i] = len(signals)
                begin = phase * 15
                if len(phases) == 1:
                    signals.append((period, offset, 0, period, period))
                else:
                    signals.append((period, offset, begin, begin + 12, begin + 14))

    feeds = defaultdict(int)
    for i in keep:
        for j in turns[i]:
            feeds[j] += 1
    continuations = 0
    for i in keep:
        lane = lanes[i]
        node = junctions.get(lane.end, lane.end)
        for j, (speed, curve) in turns[i].items():
            links.extend(((ends[i], len(splines)), (len(splines), starts[j])))
            departure = (curve[1] - curve[0]).unit()
            arrival = (curve[3] - curve[2]).unit()
            continuous = (node not in junctions and len(arms[node]) == 2 and len(turns[i]) == 1 and feeds[j] == 1 and
                          (len(approaches[node]) == 1 or departure.dot(arrival) >= 0.4))
            if continuous:
                continuations += 1
                splines.append(("lane", "-", speed, curve))
            else:
                splines.append(("turn", signal_for.get(i, "-"), speed, curve))
    print(f"Combined {len(junctions)} junction nodes into {len(set(junctions.values()))} crossings. "
          f"Aligned {aligned} crossings and removed {removed} directed lanes at crowded junctions. "
          f"Kept {continuations} simple connectors as lanes.")
    return splines, links, signals, len(keep)


def write_map(output, splines, links, signals, bounds):
    print("# Lower Manhattan, New York City. Coordinates in metres.", file=output)
    print("# Source: NYC Department of City Planning, LION street centerlines (NY State Plane EPSG:2263).", file=output)
    print(f"# {SOURCE}", file=output)
    print(f"# Source bounds (US survey feet): {', '.join(map(str, bounds))}.", file=output)
    print("# Lane widths, turn permissions and signal timing are modeled for simulation.", file=output)
    print("traffic 1", file=output)
    for i, signal in enumerate(signals):
        print(f"signal {i}", *signal, file=output)
    for i, (kind, signal, speed, curve) in enumerate(splines):
        coords = " ".join(f"{value:.5f}" for p in curve for value in (p.x, p.y))
        print(f"spline {i} {kind} {signal} {speed:.5f} {LANE_WIDTH:g} {coords}", file=output)
    for start, end in links:
        print(f"link {start} {end}", file=output)


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="write the Traffic map to this file")
    parser.add_argument("--source", type=Path, help="read a saved LION REST feature array")
    parser.add_argument("--north", type=int, default=NORTH, help="northern cutoff in US survey feet")
    args = parser.parse_args()
    bounds = WEST, SOUTH, EAST, args.north
    features = json.loads(args.source.read_text(encoding="utf-8")) if args.source else fetch_streets(bounds)
    lanes = list(road_lanes(features, bounds))
    splines, links, signals, kept = build_map(lanes)
    if len(splines) > 16384 or len(signals) > 4096:
        parser.error(f"map exceeds engine limits ({len(splines)} splines, {len(signals)} signals)")
    with args.output.open("w", encoding="ascii", newline="\n") as output:
        write_map(output, splines, links, signals, bounds)
    print(f"Kept {kept}/{len(lanes)} directed streets, {len(splines)} splines, "
          f"{len(links)} links, {len(signals)} signal phases.")
