/* SPDX-License-Identifier: GPL-3.0-only */
/* One pendulum and six independently suspended tubes. All motion and impact
 * decisions advance from the sample clock, including when the LCD is busy. */
typedef struct {
    float vx, vz, breeze_x, breeze_z, drive_x, drive_z, amplitude;
    float ring_vx, ring_vz, base_ax, base_az;
    float tube_vx[CHIME_COUNT], tube_vz[CHIME_COUNT];
    float pair_lo[CHIME_COUNT], pair_hi[CHIME_COUNT], foot_lever[CHIME_COUNT];
    float stiffness[CHIME_COUNT], exposure[CHIME_COUNT], cross_flow[CHIME_COUNT];
    float eddy_x, eddy_z, sheltered_drag;
    float return_x[CHIME_COUNT], return_z[CHIME_COUNT], return_drive_x, return_drive_z, return_gain;
    float veer, pressure_x, pressure_z, tube_breeze_x, tube_breeze_z;
    unsigned sheltered, return_tube;
    unsigned pair_armed, onset_age[3];
    uint8_t pair_cooldown[CHIME_COUNT];
    unsigned rearm_mask, quiet_steps, lull_spacing, lull_scale, gust_step, gust_length, close_gaps;
    uint32_t random;
} ChimeWind;

static ChimeWind wind;

static unsigned wind_draw(unsigned count)
{
    return (random_word(&wind.random) >> 8) % count;
}

static void wind_init(uint32_t seed)
{
    wind = (ChimeWind){0};
    wind.random = seed ? seed : 0x19cef273u;
    wind.rearm_mask = wind.pair_armed = (1u << CHIME_COUNT) - 1u;
    for (unsigned i=0; i<3; ++i) wind.onset_age[i] = 255u;
}

/* The shafts share a full-radius cylindrical section, including across the
 * six differently tapered materials. Contacts on a decorative toe cannot
 * create a note. Precompute its limits only when one of the pitches changes. */
static void wind_tune(const uint8_t notes[CHIME_COUNT])
{
    for (unsigned a=0; a<CHIME_COUNT; ++a) {
        unsigned b = (a+1u) % CHIME_COUNT;
        int head_a = chime_head_y(notes[a]), head_b = chime_head_y(notes[b]);
        int foot_a = chime_foot_y(notes[a]), foot_b = chime_foot_y(notes[b]);
        wind.pair_lo[a] = chime_lever_at_y((head_a < head_b ? head_a : head_b)-30);
        wind.pair_hi[a] = chime_lever_at_y((foot_a > foot_b ? foot_a : foot_b)+35);
        wind.foot_lever[a] = chime_lever_at_y(foot_a);
        wind.stiffness[a] = 15.f + (foot_a-20) * .045f;
    }
}

static unsigned lull_length(unsigned spacing)
{
    return 55u + spacing * (50u + spacing) / 16u;
}

static unsigned lull_ticks(unsigned spacing, unsigned scale)
{
    unsigned base = lull_length(spacing);
    /* Preserve the old mean (110% of the nominal lull). At the widest
     * settings narrow the reach of the extremes, keeping the maximum
     * onset-to-onset wait below 17 s. */
    unsigned spread = base < 500u ? base : 500u + (base-500u)/5u;
    return (110u*(base-spread) + scale*spread)/100u;
}

static unsigned next_lull(unsigned spacing)
{
    /* A breeze can arrive in two or three puffs. A short gap makes one
     * more close follower likelier; a broad range within each band keeps
     * both ordinary pauses and the less frequent long lulls unmetered. */
    unsigned pick = wind_draw(100u);
    unsigned fine = wind.random & 255u;
    unsigned scale;
    if (wind.close_gaps < 2u && pick < (wind.close_gaps ? 43u : 22u)) {
        ++wind.close_gaps;
        scale = 18u + 34u*fine/255u;
    } else {
        wind.close_gaps = 0;
        scale = pick >= 80u ? 170u + 90u*fine/255u : 62u + 86u*fine/255u;
    }
    wind.lull_scale = scale;
    return lull_ticks(spacing,scale);
}

static void begin_gust(unsigned strength, unsigned spacing, unsigned variation)
{
    unsigned tube = wind_draw(CHIME_COUNT);
    float skew = ((int)wind_draw(61) - 30) * .01f;
    wind.drive_x = chime_unit_x[tube] - skew * chime_unit_z[tube];
    wind.drive_z = chime_unit_z[tube] + skew * chime_unit_x[tube];
    /* Variability changes the spread on either side of the selected wind.
     * Draw the same sequence at every setting for like-for-like auditions. */
    float scatter = ((int)wind_draw(201) - 100) * .0001f * variation;
    /* The smallest breeze just reaches the inner rim on its longer puffs.
     * Sail drive scales with the travel from rest to the nearer tubes. */
    float near_calm = strength<15u ? .0025f*(15u-strength) : 0.f;
    wind.amplitude = (.441f - near_calm + .01089f * strength) * (1.f + .72f * scatter);
    /* A broad breeze reaches all tubes. Occasionally its faster edge passes
     * along one side of the ring, then veers. The upstream tube receives
     * more drag than the adjacent tube sheltered behind it. */
    unsigned edge = wind_draw(10u);
    unsigned upstream = (tube + (edge & 1u ? 2u : 4u)) % CHIME_COUNT;
    /* A straight breeze can also move a windward tube into its sheltered
     * neighbor. The upstream wake and the gust's change of direction are
     * separate; the widest front gives a gentler differential load. */
    wind.sheltered = (upstream + (edge&1u ? 5u : 1u)) % CHIME_COUNT;
    wind.veer = edge < 7u ? (edge & 1u ? .72f : -.72f) : 0.f;
    /* A veering front can reach the other side of the ring later. Air drag
     * on that shaft builds gradually and can carry it into a different pair. */
    wind.return_tube = edge < 7u ? (tube + (edge&1u ? 4u : 2u)) % CHIME_COUNT : CHIME_COUNT;
    wind.return_gain = strength>=15u ? 28.f : (28.f/15.f)*strength;
    /* A curved gust front can spread or converge as it crosses the ring.
     * Its lateral gradient is stable for the whole puff. */
    float gradient = (wind.random & 1u ? -1.f : 1.f) * (1.4f + .08f*((wind.random>>1)&15u));
    for (unsigned i=0; i<CHIME_COUNT; ++i) {
        float facing = chime_unit_x[i]*wind.drive_x + chime_unit_z[i]*wind.drive_z;
        wind.cross_flow[i] = gradient*(chime_unit_z[i]*wind.drive_x-chime_unit_x[i]*wind.drive_z);
        wind.exposure[i] = .75f - .45f*facing;
        if (i == upstream) wind.exposure[i] += edge == 9u ? 5.7f : 6.9f;
    }
    wind.gust_step = 0;
    wind.gust_length = 55u + wind_draw(28u);  /* 0.44–0.66 seconds */
    wind.lull_spacing = spacing;
    wind.quiet_steps = next_lull(spacing);
}

/* The suspended assembly rocks at the top of its upper cord. The same air pressure
 * drives a slower, damped pendulum while individual contacts remain in its
 * local frame. At larger angles the three loaded cords resist tilting. */
static void swing_ring(ChimePose *pose)
{
    const float dt = CHIME_STEP_MS * .001f;
    float x = pose->ring_tilt_x, z = pose->ring_tilt_z;
    float restoring = 6.25f + 80.f*(x*x+z*z);
    float ax=1.25f*wind.breeze_x - restoring*x - 2.05f*wind.ring_vx;
    float az=1.25f*wind.breeze_z - restoring*z - 2.05f*wind.ring_vz;
    float old_vx=wind.ring_vx, old_vz=wind.ring_vz;
    wind.ring_vx += dt*ax; wind.ring_vz += dt*az;
    x += dt*wind.ring_vx; z += dt*wind.ring_vz;
    const float limit=CHIME_RING_TILT_LIMIT;
    float square=x*x+z*z;
    if (square>limit*limit) {
        float length=.5f*(limit+square/limit);
        float nx=x/length, nz=z/length;
        x=limit*nx; z=limit*nz;
        float outward=wind.ring_vx*nx+wind.ring_vz*nz;
        if (outward>0.f) {
            wind.ring_vx-=outward*nx; wind.ring_vz-=outward*nz;
            /* Once the cords take up, use the constrained acceleration;
             * cord elasticity spreads an abrupt stop over several ticks. */
            ax=(wind.ring_vx-old_vx)/dt; az=(wind.ring_vz-old_vz)/dt;
            ax=ax < -4.f ? -4.f : ax > 4.f ? 4.f : ax;
            az=az < -4.f ? -4.f : az > 4.f ? 4.f : az;
        }
    }
    pose->ring_tilt_x=x; pose->ring_tilt_z=z;
    /* Coordinates are horizontal displacements in ring radii, measured at
     * clapper height. In the turning frame the angular acceleration enters
     * with the opposite sign, over the hook-to-contact-height lever. */
    const float arm=(CHIME_TOP_ANCHOR_Y-CHIME_CLAPPER_Y)/(float)CHIME_RING_RADIUS;
    wind.base_ax=-arm*ax; wind.base_az=-arm*az;
}

static void move_clapper(ChimePose *pose, unsigned strength, unsigned spacing, unsigned variation)
{
    const float dt = .008f;
    float force = 0.f, twist = 0.f, gust_phase = 0.f;
    if (spacing != wind.lull_spacing && wind.quiet_steps) {
        wind.quiet_steps = wind.quiet_steps * lull_ticks(spacing,wind.lull_scale) / lull_ticks(wind.lull_spacing,wind.lull_scale);
        wind.lull_spacing = spacing;
    }
    if (!strength) {
        wind.gust_step = wind.gust_length = wind.quiet_steps = wind.close_gaps = 0;
    } else {
        if (wind.gust_step == wind.gust_length) {
            if (wind.quiet_steps) --wind.quiet_steps;
            else begin_gust(strength, spacing, variation);
        }
        if (wind.gust_step < wind.gust_length) {
            float t = (float)++wind.gust_step / (float)wind.gust_length;
            force = (4.f * t * (1.f - t)) * wind.amplitude;
            twist = wind.veer * t*t;
            gust_phase = t;
        }
    }
    /* Air loads the sail first. Its drag pulls the clapper, whose inertia and
     * gravity carry it on into the quiet space after each gust. */
    wind.pressure_x = force * (wind.drive_x - twist*wind.drive_z);
    wind.pressure_z = force * (wind.drive_z + twist*wind.drive_x);
    /* The side load grows behind the leading edge, then vanishes with wind
     * pressure. The tubes' own momentum carries their divergent rebounds. */
    wind.eddy_x = -gust_phase*wind.pressure_z;
    wind.eddy_z = gust_phase*wind.pressure_x;
    wind.return_drive_x = wind.return_gain*gust_phase*wind.pressure_x;
    wind.return_drive_z = wind.return_gain*gust_phase*wind.pressure_z;
    /* The leading edge reaches all six shafts before the upwind tube's
     * wake starts screening its neighbor. */
    float front = 1.f-gust_phase;
    wind.sheltered_drag = 2.f + 2.55f*front*front;
    wind.breeze_x += .09f * (wind.pressure_x - wind.breeze_x);
    wind.breeze_z += .09f * (wind.pressure_z - wind.breeze_z);
    swing_ring(pose);
    /* Gravity hangs the tubes and clapper vertically in the world. Their
     * rest line in the tilted frame points slightly against the ring angle. */
    const float lever=(CHIME_CLAPPER_EYE_Y-CHIME_CLAPPER_Y)/(float)CHIME_RING_RADIUS;
    wind.vx += dt * (20.2f * wind.breeze_x + wind.base_ax - 13.f * (pose->clapper_x + lever*pose->ring_tilt_x) - 2.5f * wind.vx);
    wind.vz += dt * (20.2f * wind.breeze_z + wind.base_az - 13.f * (pose->clapper_z + lever*pose->ring_tilt_z) - 2.5f * wind.vz);
    pose->clapper_x += dt * wind.vx;
    pose->clapper_z += dt * wind.vz;
    /* At a large tilt the suspension pulls outward motion back toward the
     * centre. A gust aimed through the gap between tubes stays inside the rig. */
    const float reach = .86f;
    float square = pose->clapper_x * pose->clapper_x + pose->clapper_z * pose->clapper_z;
    if (square > reach * reach) {
        float length = .5f * (reach + square / reach);
        float nx = pose->clapper_x / length, nz = pose->clapper_z / length;
        pose->clapper_x = nx * reach;
        pose->clapper_z = nz * reach;
        float outward = wind.vx * nx + wind.vz * nz;
        if (outward > 0.f) {
            wind.vx -= 1.12f * outward * nx;
            wind.vz -= 1.12f * outward * nz;
        }
    }
}

static void swing_tubes(ChimePose *pose)
{
    const float dt = .008f;
    /* The broad face of every shaft catches the same front as the sail.
     * The differential load down its length builds more slowly. The lee
     * tube receives less front pressure; its neighbor can brush it. */
    wind.tube_breeze_x += .018f*(wind.breeze_x-wind.tube_breeze_x);
    wind.tube_breeze_z += .018f*(wind.breeze_z-wind.tube_breeze_z);
    const float lever=(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y)/(float)CHIME_RING_RADIUS;
    for (unsigned i = 0; i < CHIME_COUNT; ++i) {
        float target_x = i==wind.return_tube ? wind.return_drive_x : 0.f;
        float target_z = i==wind.return_tube ? wind.return_drive_z : 0.f;
        wind.return_x[i] += .016f*(target_x-wind.return_x[i]);
        wind.return_z[i] += .016f*(target_z-wind.return_z[i]);
        float broad = i == wind.sheltered ? wind.sheltered_drag : 4.55f;
        float drag = 2.65f * wind.exposure[i];
        float k = wind.stiffness[i];
        wind.tube_vx[i] += dt*(wind.return_x[i] + broad*wind.pressure_x + wind.cross_flow[i]*wind.eddy_x + drag*wind.tube_breeze_x + wind.base_ax - k*(pose->tube_x[i]+lever*pose->ring_tilt_x) - .95f*wind.tube_vx[i]);
        wind.tube_vz[i] += dt*(wind.return_z[i] + broad*wind.pressure_z + wind.cross_flow[i]*wind.eddy_z + drag*wind.tube_breeze_z + wind.base_az - k*(pose->tube_z[i]+lever*pose->ring_tilt_z) - .95f*wind.tube_vz[i]);
        pose->tube_x[i] += dt*wind.tube_vx[i];
        pose->tube_z[i] += dt*wind.tube_vz[i];
        /* At large tilt the tension in the suspending cord stops further
         * outward travel while still allowing the tube to swing sideways. */
        const float reach = .76f;
        float x = pose->tube_x[i], z = pose->tube_z[i];
        float square = x*x + z*z;
        if (square > reach*reach) {
            float length = .5f*(reach+square/reach);
            float nx=x/length, nz=z/length;
            pose->tube_x[i] = reach*nx; pose->tube_z[i] = reach*nz;
            float outward = wind.tube_vx[i]*nx + wind.tube_vz[i]*nz;
            if (outward > 0.f) {
                wind.tube_vx[i] -= 1.1f*outward*nx;
                wind.tube_vz[i] -= 1.1f*outward*nz;
            }
        }
    }
}

/* Return the strength of a new impact, or zero. Contact reaction is applied
 * even below the audible threshold: a held clapper cannot chatter. */
static unsigned tube_contact(ChimePose *pose, unsigned tube, unsigned held)
{
    const float contact = CHIME_CLAPPER_RADIUS + CHIME_TUBE_RADIUS;
    float ux = chime_rest_x(tube), uz = chime_rest_z(tube);
    float dx = ux + pose->tube_x[tube] - pose->clapper_x;
    float dz = uz + pose->tube_z[tube] - pose->clapper_z;
    float square = dx * dx + dz * dz;
    unsigned bit = 1u << tube;
    if (square > (contact + .035f) * (contact + .035f)) wind.rearm_mask |= bit;
    if (square >= contact * contact) return 0;
    /* Step travel is small relative to the collision circle. A pair of
     * Newton steps gives its normal without a target math-library call. */
    float distance = .5f * (contact + square / contact);
    distance = .5f * (distance + square / distance);
    float nx = dx / distance, nz = dz / distance;
    float approach = (wind.vx - wind.tube_vx[tube])*nx + (wind.vz - wind.tube_vz[tube])*nz;
    /* When the clapper is already touching the sounding tube, a second
     * shaft can yield to it instead of shoving it through the first shaft. */
    if (held) {
        pose->tube_x[tube] += (contact - distance) * nx;
        pose->tube_z[tube] += (contact - distance) * nz;
    } else {
        pose->clapper_x -= (contact - distance) * nx;
        pose->clapper_z -= (contact - distance) * nz;
    }
    if (approach <= 0.f) return 0;
    wind.vx -= 1.30f * approach * nx;
    wind.vz -= 1.30f * approach * nz;
    wind.tube_vx[tube] += .34f * approach * nx;
    wind.tube_vz[tube] += .34f * approach * nz;
    unsigned armed = wind.rearm_mask & bit;
    wind.rearm_mask &= ~bit;
    if (!armed || approach < .18f) return 0;
    /* A glancing tap and a heavy gust remain distinguishable even near
     * the top of the wind control. */
    unsigned velocity = (unsigned)(12.f + 28.f * approach);
    return velocity > 127u ? 127u : velocity;
}

/* Closest separation between neighboring shafts at a shared height. For
 * the slight tilts of long chimes their horizontal section stays circular.
 * Both axes are linear in height, so this is a bounded quadratic minimum. */
static unsigned neighbor_contact(ChimePose *p, unsigned a, unsigned b, float *hit_lever)
{
    const float width = 2.f * CHIME_TUBE_RADIUS;
    float rx = chime_rest_x(b)-chime_rest_x(a), rz = chime_rest_z(b)-chime_rest_z(a);
    float sx = p->tube_x[b]-p->tube_x[a], sz = p->tube_z[b]-p->tube_z[a];
    float slope = sx*sx + sz*sz;
    float lever = wind.pair_hi[a];
    if (slope > .0001f) {
        float near = -(rx*sx + rz*sz)/slope;
        if (near < lever) lever = near > wind.pair_lo[a] ? near : wind.pair_lo[a];
    }
    float dx = rx + lever*sx, dz = rz + lever*sz;
    float square = dx*dx + dz*dz;
    unsigned bit = 1u << a;
    const float release = (width+.055f)*(width+.055f);
    if (square <= release) {
        /* A rigid shaft's foot rises on a swing. Only close pairs need the
         * exact limit; leave clearance above both rounded ends. */
        float low_a = wind.foot_lever[a]*chime_swing_cosine(p->tube_x[a],p->tube_z[a]);
        float low_b = wind.foot_lever[b]*chime_swing_cosine(p->tube_x[b],p->tube_z[b]);
        float end = (low_a < low_b ? low_a : low_b) - 22.f/(CHIME_SUSPENSION_Y-CHIME_CLAPPER_Y);
        if (end < wind.pair_lo[a]) {
            wind.pair_armed |= bit;
            return 0;
        }
        if (lever > end) {
            lever = end;
            dx = rx+lever*sx; dz = rz+lever*sz;
            square = dx*dx+dz*dz;
        }
    }
    if (square > release) wind.pair_armed |= bit;
    if (square >= width*width) return 0;
    float distance = .5f*(width + square/width);
    distance = .5f*(distance + square/distance);
    float nx=dx/distance, nz=dz/distance;
    float approach = lever*((wind.tube_vx[a]-wind.tube_vx[b])*nx + (wind.tube_vz[a]-wind.tube_vz[b])*nz);
    float separate = .5f*(width-distance)/lever;
    p->tube_x[a] -= separate*nx; p->tube_z[a] -= separate*nz;
    p->tube_x[b] += separate*nx; p->tube_z[b] += separate*nz;
    if (approach <= 0.f) return 0;
    float impulse = .68f*approach/lever;
    wind.tube_vx[a] -= impulse*nx; wind.tube_vz[a] -= impulse*nz;
    wind.tube_vx[b] += impulse*nx; wind.tube_vz[b] += impulse*nz;
    unsigned armed = wind.pair_armed & bit;
    wind.pair_armed &= ~bit;
    if (!armed || approach < .18f) return 0;
    *hit_lever = lever;
    /* The paired touch spreads a smaller total excitation over two tubes. */
    return (unsigned)(15.f + 47.f*approach/(approach+1.55f));
}

static void count_onset(void)
{
    wind.onset_age[2] = wind.onset_age[1];
    wind.onset_age[1] = wind.onset_age[0];
    wind.onset_age[0] = 0;
}

static unsigned wind_step(ChimePose *pose, unsigned strength, unsigned spacing,
                          unsigned variation, unsigned *hit_tube, unsigned *partner, uint32_t now_ms)
{
    for (unsigned i=0; i<3; ++i) if (wind.onset_age[i] < 255u) ++wind.onset_age[i];
    for (unsigned i=0; i<CHIME_COUNT; ++i) if (wind.pair_cooldown[i]) --wind.pair_cooldown[i];
    int room = wind.onset_age[0]>=10u && wind.onset_age[2]>=30u;
    move_clapper(pose, strength, spacing, variation);
    swing_tubes(pose);
    unsigned velocity = 0;
    *partner = CHIME_COUNT;
    for (unsigned a=0; a<CHIME_COUNT; ++a) {
        unsigned b = (a+1u)%CHIME_COUNT;
        float lever = 0.f;
        unsigned impact = neighbor_contact(pose, a, b, &lever);
        /* The two ringing pitches from one touch share one attack. Another
         * pair may answer 80 ms later while the first pair re-arms. */
        if (strength && impact && !velocity && !wind.pair_cooldown[a] && room) {
            pose->pair_a = (uint8_t)a; pose->pair_b = (uint8_t)b;
            pose->pair_lever = lever; pose->pair_ms = now_ms;
            *hit_tube = a;
            *partner = b;
            velocity = impact;
            wind.pair_cooldown[a] = 40u;
            count_onset();
        }
    }
    for (unsigned tube = 0; tube < CHIME_COUNT; ++tube) {
        unsigned impact = tube_contact(pose, tube, velocity && *partner == CHIME_COUNT);
        if (strength && impact && !velocity && room) {
            *hit_tube = tube;
            velocity = impact;
            count_onset();
        }
    }
    /* The hanging sail trails the joint through a clapper rebound. It does
     * not reverse in a single tick when the clapper touches a tube. */
    pose->sail_x += .085f*(1.35f*pose->clapper_x + .17f*wind.breeze_x - pose->sail_x);
    pose->sail_z += .085f*(1.35f*pose->clapper_z + .17f*wind.breeze_z - pose->sail_z);
    return velocity;
}
