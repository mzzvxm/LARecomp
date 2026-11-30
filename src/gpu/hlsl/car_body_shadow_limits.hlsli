#ifndef MCLA_CAR_BODY_SHADOW_LIMITS
#define MCLA_CAR_BODY_SHADOW_LIMITS

// The clearance sweep goes to two metres. Reserve another 1.5 m for slopes
// and the distance from the vehicle origin to its underside.
static const float kBodyReceiverDrop = 3.5f;
// Fade by distance from the underside, over the gap below a lifted chassis.
static const float kBodySkyReach = 0.80f;
static const float kBodySkyFadeStart = 0.43f;
// The three- to twelve-degree rise used by the contact shadows.
static const float kBodySunStart = 0.052336f;
static const float kBodySunFull = 0.207912f;

// A grazing cast fades after most of the reach of an ordinary grounded
// chassis at five degrees of elevation, and ends before it sweeps the street.
static const float kBodyCastFadeStart = 6.0f;
static const float kBodyCastReach = 8.0f;
// Reject a sun below the local receiver plane, and ease in from grazing incidence.
static const float kBodyLocalSunStart = 0.02f;
static const float kBodyLocalSunFull = 0.08f;
// At grazing angles a low chassis fits the near shadow better than the roof line.
static const float kBodyTrimSunStart = 0.25f;
static const float kBodyTrimSunEnd = 0.75f;
static const float kBodyGrazingTrim = 0.55f;
static const float kBodyGrazingInset = 0.08f;
// Allow a small depth seam at the underside.
static const float kBodyReceiverAboveFloor = 0.015f;

#endif
