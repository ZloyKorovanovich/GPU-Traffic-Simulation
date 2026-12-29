Urban traffic simulation

The project simulates thousands of cars moving through a city road network in real
time. You can use it to study where queues form and how changing traffic light
phases affects the number of cars that cross an intersection per minute.

What the project optimizes

How to simulate thousands of cars efficiently

The graphics processing unit (GPU) groups cars by road segment and sorts them by
distance traveled along that segment. Each car can then find the nearest vehicle
ahead and calculate a safe speed without checking every other vehicle. The program
identifies conflicting paths at intersections once, when it loads the map.

How to increase intersection throughput

When two cars approaching from opposite directions can go straight in separate
lanes, both can cross on the same green. The map generator gives those approaches
a shared phase. If one car turns left across the path of the oncoming car, the
simulator lets them through one at a time.

The map file defines the signal schedules, which stay fixed throughout the
simulation. To compare two schedules, run two versions of the same map with the
same car count (--cars) and random seed (--seed).

How the simulation works

For each car, the program tracks the current road segment, the distance from the
start of that segment to the front bumper, the car's speed, and the next segment
it will take. These values help the simulation find the car ahead, brake before an
intersection, and position the white arrow on the screen.

A frame is one image sent to the screen. A tick is one simulation step lasting
1/60 of a second. A frame can contain zero, one, or two ticks. At 120 frames per
second, for example, two consecutive frames often show the cars in the same
positions even though the camera has moved.

Before the first frame

At startup, the program loads the embedded copy of maps/city.txt. Use --map to
select a different text file. The map describes a directed graph. Cars can follow
each segment only in the direction specified by the map.

• spline … lane
  A section of a traffic lane. On the approach to an intersection, the end of the
  lane marks the stop line.

• spline … turn
  A path through an intersection. This includes going straight across.

• link A B
  A permitted transition from the end of spline A to the start of spline B.

• signal
  A traffic light schedule. Several paths can share one schedule.

Each spline is a cubic Bézier curve with four control points. Equal increments of
the curve parameter can cover different distances on different parts of the curve.
To keep speeds consistent, the CPU calculates the cumulative distance from the
start of the curve to each of 65 sample points. During the simulation, the GPU
uses this table to convert a distance in meters back into a curve parameter.

The CPU uses the same samples to build the road surface. One quadrilateral is
enough for a straight section. On a bend, the algorithm splits the section where
either edge of the road deviates most from a straight line. It repeats until the
deviation at every sample is at most 2 cm. The renderer reuses this geometry in
every frame.

The CPU then identifies conflicting paths, places the cars, and uploads the data
to the GPU. See src/traffic.c for map loading and road geometry, and
src/collision.c for intersection preparation.

How the program builds a frame

The main loop is in src/main.c. The central processing unit (CPU) handles input
and records Vulkan commands. The graphics processing unit (GPU) runs the
simulation and draws the scene. The program uses a single Vulkan queue for
compute, graphics, and presentation.

    CPU      Input → wait for the previous frame → acquire an image
             ↓
    CPU      Record commands → submit to the queue (vkQueueSubmit)
             ↓
    GPU      0–2 ticks → roads → centerlines → cars → debug panels
             ↓
    Display  Present the finished image (vkQueuePresentKHR)

1. Preparing the frame

The CPU polls GLFW for events and handles pause, reset, and camera movement. In
gpu_cmd_screen_begin, it waits for the previous submission to finish using
vkWaitForFences, acquires a swapchain image with vkAcquireNextImageKHR, and begins
recording commands. The program reuses one command buffer across frames, so it
must wait for the GPU to finish executing that buffer before recording into it
again.

The program accumulates elapsed time until it has enough for a full tick. It adds
at most 33.33 ms per frame. If the window stalls for a second, the simulation runs
at most two normal ticks and discards the excess time. Minimizing the window
clears the accumulator. When the window returns, cars and traffic lights resume
where they left off. The --hidden option lets automated tests run with an
invisible window.

2. Updating traffic

For each tick, the CPU calls traffic_simulate_tick. This function records the
following operations in the command buffer.

1. keys
   Generate a sort key for each car from its spline and position.

2. radix_count → scan_local → scan_add if needed → radix_scatter
   After several passes, the car IDs are grouped by spline and ordered by distance
   along it.

3. vkCmdFillBuffer → mark_ranges
   Record the start and end of each spline's list of cars and the position of each
   car in the sorted array.

4. vkCmdFillBuffer → collision_requests.hlsl
   Select a candidate for each segment that cars are requesting to enter.

5. simulate.hlsl
   Brake, accelerate, and move cars onto the next spline when entry is allowed.

A memory barrier follows each compute dispatch. It makes the results of one pass
visible to the next. For example, all entry requests must be in place before cars
check which requests won. The CPU can keep recording commands without waiting for
each shader to finish.

On the last tick of a frame, simulate.hlsl calculates each car's front bumper
position and the direction tangent to the curve. The renderer uses these values to
place the arrow. A frame with no ticks reuses the previous positions. On the first
frame or after a reset with R, the program copies the initial car state and, if
necessary, calculates positions separately without moving the cars.

3. Drawing and presentation

In gpu_cmd_begin_rendering, the program transitions the image to
COLOR_ATTACHMENT_OPTIMAL. Vulkan clears it to black. The renderer then draws the
following layers in order.

• Gray road surface — six vertices forming two triangles per section.
  The four corners of the precomputed road section supply the vertex positions.

• Centerline — two vertices forming one line segment per section.
  The endpoints are the midpoints of the road's cross sections at the start and
  end of the section.

• White cars — three vertices forming one triangle per car.
  Each arrow uses the car's position and direction. It is 3.5 m long and 2.5 m
  wide.

• Timing panels in the debug build — six vertices per panel.
  The shader uses the window size, panel number, and text prepared by the CPU.

Each layer takes one vkCmdDraw call. For example, a single draw call with 10,000
instances renders all 10,000 cars. The vertex shader in shaders/draw.hlsl uses the
instance and vertex indices to look up the data and applies the camera position
and zoom. The fragment shader fills the pixels with the selected color. A separate
shader, shaders/hud.hlsl, draws the panels.

After vkCmdEndRendering, the image transitions to PRESENT_SRC_KHR. The CPU
finishes recording and submits the command buffer with vkQueueSubmit. The
presentation operation, vkQueuePresentKHR, waits for the semaphore that signals
the image is ready. See src/gpu/gpu.c for synchronization details.

Where the data lives

The car, road, and sorting buffers are regions of one large VkBuffer bound to a
single VkDeviceMemory allocation. The gpu_malloc function reserves a range of
bytes inside that buffer and returns its 64-bit GPU address.

• CPU memory
  The CPU uses system RAM to parse the map and prepare the geometry, conflict
  tables, and initial car state. In the debug build, it also prepares the panel
  text here.

• Device-local memory
  This holds the main Vulkan buffer. The program requires
  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT and excludes
  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT. The CPU cannot map this memory into its
  address space.

• GPU workgroup memory, declared with groupshared
  Temporary histograms, bit masks, and partial sums live here during sorting.
  Threads in the same workgroup share this memory for the lifetime of the group.

The buffer uses VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_BUFFER_USAGE_TRANSFER_DST_BIT, and
VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT. These flags let shaders access data by
device address and let Vulkan copy data between regions. The function
vkGetBufferDeviceAddress returns the base address. The CPU passes array addresses,
simulation time, tick duration, and camera settings to shaders through push
constants. These small command parameters require no separate buffer allocation.

Contents of the main buffer

• TrafficSpline — 80 bytes per spline.
  Created when the map loads.

• Cumulative distance table — 65 × 4 bytes per spline.
  Created when the map loads.

• Graph links and signal schedules — 4 bytes per link and 20 bytes per schedule.
  Created when the map loads.

• TrafficRoadQuad — 40 bytes per road section.
  Created when the map loads.

• TrafficCar — 32 bytes per car state.
  Updated every tick.

• TrafficTransform — 16 bytes for each car's position and direction.
  Updated on the last tick of the frame.

• Conflict and continuation tables — 8 bytes per entry.
  Created when the map loads.

• Sort keys, car ranks, spline ranges, and entry requests.
  Their sizes depend on the numbers of cars and splines. Updated every tick.

For example, the record for car i is at cars_address + 32 × i. The shader reads it
with vk::RawBufferLoad and writes the new state to another array with
vk::RawBufferStore.

Why use two working arrays for the cars? If the car ahead moved while the
following car was still calculating a safe gap, the result would depend on the
order in which the GPU ran the threads. Instead, all threads read state A and
write state B for the entire tick. The CPU swaps the addresses of A and B for the
next tick. This avoids copying the full array between ticks. A third array holds
the initial state for resets.

During loading, gpu_memcopy records vkCmdUpdateBuffer commands in chunks of up to
64 KiB. The program uses no separate transfer queue or staging buffer. On reset,
vkCmdCopyBuffer copies data within GPU memory. Car positions stay on the GPU
during simulation. In the debug build, the CPU retrieves timing query results
after the previous frame finishes.

The C and HLSL code share the structure definitions in src/traffic_shared.h.

How cars avoid collisions

On a lane, the key question is how much room remains behind the car ahead. At an
intersection, the simulation also checks whether two paths cross and whether the
other car has cleared the shared part of the road.

Finding the car ahead

At the start of a tick, the GPU sorts pairs consisting of a key and a car ID. The
upper bits of the key identify the spline. The lower 18 bits encode the fraction
of the spline the car has traveled. For two cars on the same spline, a smaller key
usually means the car is closer to the start.

The shader in shaders/build_index.hlsl uses a stable radix sort. Each pass
processes four bits, giving 16 possible digit values.

1. radix_count counts how many keys in each workgroup have each digit value.

2. scan_local computes prefix sums that tell each group where to start writing its
   keys. For larger arrays, the algorithm repeats the scan on group totals, and
   scan_add applies the resulting offsets.

3. radix_scatter places the pairs in their new positions while preserving the
   order of equal digits. The embedded map uses eight passes.

After sorting, ranges gives the start and end of each spline's list of cars. The
ranks array gives each car's position in the sorted array. Usually the shader can
find the leader by looking at the next entry. When several distances share a key,
it uses binary search to locate the relevant range and compares exact distances.
If two positions match exactly, the lower car ID takes precedence.

The forward_gap function in shaders/collision.hlsl also checks the next segment
and nearby continuations of the road. This catches a car whose front bumper has
moved onto another spline while its rear still occupies the previous one.

The shader limits speed to sqrt(max(0, v² + 2 × 6 × gap)). Here v is the speed of
the car ahead, gap is the remaining free distance, and 6 m/s² is the assumed
braking rate. Acceleration is capped at 3 m/s². The distance traveled in one tick
also cannot exceed the available gap.

A braking example

A car is moving at 9 m/s with its front bumper at the 19 m mark. A stationary car
ahead has its front bumper at 25 m. Assume no other constraints apply.

1. The front bumpers are 6 m apart. Subtract the car length of 3.5 m and the
   safety margin of 1 m. That leaves 1.5 m of free space.

2. The leader's speed is zero. The following car's speed limit is sqrt(2 × 6 ×
   1.5), or about 4.24 m/s.

3. In one tick, the car travels about 4.24 / 60 ≈ 0.071 m, or 7.1 cm. The shader
   measures the gap again on the next tick.

Conflicts at intersections

When the map loads, build_conflicts divides each turn path into 64 line segments.
It first uses bounding boxes to discard pairs that are clearly too far apart. For
the remaining pairs, it checks whether the segments intersect and how close they
come. The 2.65 m threshold includes the car width of 2.5 m and a 15 cm margin for
approximating curves with straight segments.

For each conflicting pair, the CPU records how far the front bumper must travel
along the other path before the rear of the car clears the conflict zone. If that
point lies beyond the end of the spline, the check continues onto the following
segments. The build_tails function finds these segments in advance. Nearby
sections of a continuous route already covered by the following-distance check are
excluded from the conflict list.

On each tick, shaders/collision_requests.hlsl checks cars that could reach the end
of their spline during that tick. A car can request entry if the signal permits
it, the path ahead is clear, and no car occupies the conflict zone. Before
entering a turn, crossing_has_room also checks for space beyond the intersection,
allowing for cars already crossing. A blocked exit can therefore keep a car at the
stop line even on green.

The GPU resolves entry requests in two stages.

1. Each eligible car submits its ID to the destination spline's request slot using
   the atomic operation InterlockedMin. If two cars want to enter the same lane,
   the slot keeps the lower ID.

2. After a memory barrier, wins_entry checks that the car won its own destination
   slot and that no conflicting path has a request with a lower ID. Independent
   paths can receive permission at the same time.

A car that loses stops at the boundary and tries again on the next tick. It keeps
its chosen turn while it waits. After a successful transition,
shaders/simulate.hlsl uses the car's own random number generator to pick the next
permitted link.

The model has limits. ID priority gives reproducible results but does not account
for waiting time. The program computes geometric conflicts for turn splines.
Simply crossing two ordinary lane splines on a custom map will not automatically
create a signalized intersection.

How traffic lights work

A traffic light controls when a car may enter a particular turn spline. The
centerline shows its color. Both the movement logic and the renderer call
signal_state in shaders/common.hlsl using the simulation time at the start of the
tick.

Here is a schedule from tests/junctions.txt.

    signal 11 30 0 0 12 14

The schedule ID is 11 and the period is 30 seconds. The first zero is the cycle
offset. The final three numbers mark the start of green, the end of green, and the
end of yellow. To find the current phase, the shader adds the offset to simulation
time and takes the remainder after division by the period.

• From 0 to 12 seconds — green.
  A car may request entry.

• From 12 to 14 seconds — yellow.
  Approaching cars brake for the stop line. New entries are closed.

• From 14 to 30 seconds — red.
  Cars wait for the next green.

The light turns yellow at exactly 12.0 seconds and red at 14.0 seconds. The cycle
restarts at 30.0 seconds. A car already in the intersection continues its
maneuver. A blue centerline marks a path without a traffic light. Cars still check
following distance, conflicts, and available space.

Why opposing cars sometimes move together and sometimes wait

When generating the city map, maps/generate_city.py considers intersections with
at least three street arms and two incoming approaches. It considers the most
nearly opposite approaches first, allowing up to 30 degrees of deviation from
directly opposite headings. Two approaches share a phase if at least one pair of
paths leaves enough clearance for both cars. The GPU checks the specific maneuvers
each car has chosen.

Where phases alternate, each phase gets 12 seconds of green and 2 seconds of
yellow. All signals then stay red for one second. If an intersection has only one
shared phase, it stays green. For custom maps, the program reads the schedules
directly from the file.

At the test intersection controlled by signal 11, two cars approach from opposite
directions on splines 0 and 1. The exits are clear. Both cars reach the stop line
on the same tick while the light is green.

1. The car from the west goes straight, 0 → 42.
   The car from the east goes straight, 1 → 4.
   Both enter on the same tick in separate lanes.

2. The car from the west turns left, 0 → 3.
   The car from the east goes straight, 1 → 4.
   The paths cross. In this test the first car has the lower ID, so the second
   waits until the path is clear.

The collision_tests function in tests/test_traffic.c checks both cases. Green lets
a car request entry. The final decision depends on its chosen path and the
positions of other cars.

How to see this in the program

From the project directory, build the debug version and run it with one simulation
tick per frame.

    make debug
    ./out/debug/traffic.exe --cars 10000 --fixed

FRAME shows the time between frames. GPU TICK shows the average GPU time for one
simulation step. SIM covers all ticks in the frame, and DRAW covers rendering.
SORT is part of SIM, so count it only once. Press Space to pause the simulation.
You can still move the camera and see the scene redraw while the cars and traffic
lights stay frozen.

The release build, out/release/traffic.exe, disables the panels and profiling. See
README.md for the other launch options and the map file format.
