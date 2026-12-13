/* Android 4 (Jelly Bean 4.1-4.4) scrolling, ported line by line from AOSP:
 *   frameworks/native/libs/input/VelocityTracker.cpp  (LeastSquaresVelocityTrackerStrategy, degree 2, "lsq2")
 *   frameworks/base/core/java/android/widget/OverScroller.java (SplineOverScroller: fling)
 *   frameworks/base/core/java/android/view/ViewConfiguration.java (fling limits, scroll friction)
 * Copyright (C) 2012 The Android Open Source Project, Licensed under the Apache License, Version 2.0.
 * Only the language changed (C++/Java to C); constants, formulas and order of operations are Android's.
 * Times are in milliseconds, positions in pixels, velocities in pixels per second (as Android). */
#pragma once
#include <math.h>
#include <stdbool.h>
#include <string.h>

/* ---------------------------------------------------------------- ViewConfiguration (mdpi, density 1.0) */
#define AOSP_MIN_FLING_VELOCITY 50.0f     /* MINIMUM_FLING_VELOCITY, dips/s */
#define AOSP_MAX_FLING_VELOCITY 8000.0f   /* MAXIMUM_FLING_VELOCITY, dips/s */
#define AOSP_SCROLL_FRICTION 0.015f       /* SCROLL_FRICTION */

/* ---------------------------------------------------------------- VelocityTracker (lsq2) */
#define AOSP_HISTORY_SIZE 20
#define AOSP_HORIZON 100.0                /* ms */
#define AOSP_ASSUME_POINTER_STOPPED_TIME 40.0 /* ms */

struct aosp_vt { double t[AOSP_HISTORY_SIZE]; float x[AOSP_HISTORY_SIZE], y[AOSP_HISTORY_SIZE]; int index, count; double last_t; };

static inline void aosp_vt_clear(struct aosp_vt *v) { v->index = 0; v->count = 0; v->last_t = -1e18; }
/* ACTION_DOWN clears; ACTION_MOVE adds; ACTION_UP is not added (VelocityTracker::addMovement) */
static inline void aosp_vt_add(struct aosp_vt *v, double t, float x, float y) {
	if (v->count && t >= v->last_t + AOSP_ASSUME_POINTER_STOPPED_TIME) v->count = 0;  /* "assume that all pointers have stopped" */
	v->last_t = t;
	if (v->count) v->index = (v->index + 1) % AOSP_HISTORY_SIZE;
	else v->index = 0;
	v->t[v->index] = t; v->x[v->index] = x; v->y[v->index] = y;
	if (v->count < AOSP_HISTORY_SIZE) v->count++;
}
static inline float aosp_dot(const float *a, const float *b, unsigned m) { float r = 0; while (m--) r += *a++ * *b++; return r; }
static inline float aosp_norm(const float *a, unsigned m) { float r = 0; while (m--) { float t = *a++; r += t * t; } return sqrtf(r); }
/* solveLeastSquares: weighted least squares by Gram-Schmidt QR (as in VelocityTracker.cpp) */
static inline bool aosp_solve_ls(const float *x, const float *y, const float *w, unsigned m, unsigned n, float *outB) {
	float a[3][AOSP_HISTORY_SIZE], q[3][AOSP_HISTORY_SIZE], r[3][3], wy[AOSP_HISTORY_SIZE];
	for (unsigned h = 0; h < m; h++) { a[0][h] = w[h]; for (unsigned i = 1; i < n; i++) a[i][h] = a[i - 1][h] * x[h]; }
	for (unsigned j = 0; j < n; j++) {
		for (unsigned h = 0; h < m; h++) q[j][h] = a[j][h];
		for (unsigned i = 0; i < j; i++) { float dot = aosp_dot(q[j], q[i], m); for (unsigned h = 0; h < m; h++) q[j][h] -= dot * q[i][h]; }
		float norm = aosp_norm(q[j], m);
		if (norm < 0.000001f) return false;
		float inv = 1.0f / norm;
		for (unsigned h = 0; h < m; h++) q[j][h] *= inv;
		for (unsigned i = 0; i < n; i++) r[j][i] = i < j ? 0 : aosp_dot(q[j], a[i], m);
	}
	for (unsigned h = 0; h < m; h++) wy[h] = y[h] * w[h];
	for (unsigned i = n; i-- != 0;) {
		outB[i] = aosp_dot(q[i], wy, m);
		for (unsigned j = n - 1; j > i; j--) outB[i] -= r[i][j] * outB[j];
		outB[i] /= r[i][i];
	}
	return true;
}
/* LeastSquaresVelocityTrackerStrategy::getEstimator, then computeCurrentVelocity(1000, maxVelocity) */
static inline void aosp_vt_velocity(const struct aosp_vt *v, float *vx, float *vy) {
	*vx = *vy = 0;
	if (!v->count) return;
	float x[AOSP_HISTORY_SIZE], y[AOSP_HISTORY_SIZE], w[AOSP_HISTORY_SIZE], time[AOSP_HISTORY_SIZE];
	unsigned m = 0; int index = v->index; double newest = v->t[v->index];
	do {
		double age = newest - v->t[index];
		if (age > AOSP_HORIZON) break;
		x[m] = v->x[index]; y[m] = v->y[index]; w[m] = 1.0f;       /* chooseWeight: WEIGHTING_NONE */
		time[m] = (float)(-age * 0.001);                           /* seconds */
		index = (index == 0 ? AOSP_HISTORY_SIZE : index) - 1;
	} while (++m < (unsigned)v->count);
	unsigned degree = 2;
	if (degree > m - 1) degree = m - 1;
	if (degree >= 1) {
		float xb[3], yb[3];
		if (aosp_solve_ls(time, x, w, m, degree + 1, xb) && aosp_solve_ls(time, y, w, m, degree + 1, yb)) { *vx = xb[1]; *vy = yb[1]; }
	}
	if (*vx > AOSP_MAX_FLING_VELOCITY) *vx = AOSP_MAX_FLING_VELOCITY;
	if (*vx < -AOSP_MAX_FLING_VELOCITY) *vx = -AOSP_MAX_FLING_VELOCITY;
	if (*vy > AOSP_MAX_FLING_VELOCITY) *vy = AOSP_MAX_FLING_VELOCITY;
	if (*vy < -AOSP_MAX_FLING_VELOCITY) *vy = -AOSP_MAX_FLING_VELOCITY;
}

/* ---------------------------------------------------------------- OverScroller.SplineOverScroller (fling) */
#define AOSP_NB_SAMPLES 100
#define AOSP_INFLEXION 0.35f
#define AOSP_START_TENSION 0.5f
#define AOSP_END_TENSION 1.0f
static float aosp_spline_position[AOSP_NB_SAMPLES + 1];
static bool aosp_spline_ready;
static inline void aosp_spline_init(void) {
	if (aosp_spline_ready) return;
	const float P1 = AOSP_START_TENSION * AOSP_INFLEXION, P2 = 1.0f - AOSP_END_TENSION * (1.0f - AOSP_INFLEXION);
	float x_min = 0.0f;
	for (int i = 0; i < AOSP_NB_SAMPLES; i++) {
		const float alpha = (float)i / AOSP_NB_SAMPLES;
		float x_max = 1.0f, x, tx, coef;
		while (1) {
			x = x_min + (x_max - x_min) / 2.0f;
			coef = 3.0f * x * (1.0f - x);
			tx = coef * ((1.0f - x) * P1 + x * P2) + x * x * x;
			if (fabsf(tx - alpha) < 1E-5f) break;
			if (tx > alpha) x_max = x; else x_min = x;
		}
		aosp_spline_position[i] = coef * ((1.0f - x) * AOSP_START_TENSION + x) + x * x * x;
	}
	aosp_spline_position[AOSP_NB_SAMPLES] = 1.0f;
	aosp_spline_ready = true;
}
/* mPhysicalCoeff = GRAVITY_EARTH * 39.37 (inch/meter) * ppi * 0.84, ppi = density * 160 */
static inline double aosp_physical_coeff(void) { return 9.80665 * 39.37 * 160.0 * 0.84; }
static inline double aosp_decel_rate(void) { return log(0.78) / log(0.9); }
static inline double aosp_spline_decel(float velocity) {
	return log(AOSP_INFLEXION * fabsf(velocity) / (AOSP_SCROLL_FRICTION * aosp_physical_coeff()));
}
static inline int aosp_fling_duration(float velocity) {           /* getSplineFlingDuration, ms */
	double l = aosp_spline_decel(velocity), dm1 = aosp_decel_rate() - 1.0;
	return (int)(1000.0 * exp(l / dm1));
}
static inline double aosp_fling_distance(float velocity) {        /* getSplineFlingDistance, px */
	double l = aosp_spline_decel(velocity), dr = aosp_decel_rate(), dm1 = dr - 1.0;
	return AOSP_SCROLL_FRICTION * aosp_physical_coeff() * exp(dr / dm1 * l);
}

struct aosp_fling { bool on; double start_t, start, distance; int duration; };
/* fling(start, velocity): velocity in px/s along the scroll axis, positive = position grows */
static inline void aosp_fling_start(struct aosp_fling *f, double now, double start, float velocity) {
	aosp_spline_init();
	f->on = false;
	if (fabsf(velocity) < AOSP_MIN_FLING_VELOCITY) return;
	f->start_t = now; f->start = start;
	f->duration = aosp_fling_duration(velocity);
	f->distance = aosp_fling_distance(velocity) * (velocity < 0 ? -1 : 1);
	f->on = f->duration > 0;
}
/* update(): the position now; false when finished */
static inline bool aosp_fling_pos(struct aosp_fling *f, double now, double *pos) {
	if (!f->on) return false;
	double t = (now - f->start_t) / f->duration;
	if (t >= 1.0) { *pos = f->start + f->distance; f->on = false; return false; }
	if (t < 0) t = 0;
	int index = (int)(AOSP_NB_SAMPLES * t);
	double distanceCoef = 1.0;
	if (index < AOSP_NB_SAMPLES) {
		double t_inf = (double)index / AOSP_NB_SAMPLES, t_sup = (double)(index + 1) / AOSP_NB_SAMPLES;
		double d_inf = aosp_spline_position[index], d_sup = aosp_spline_position[index + 1];
		double velocityCoef = (d_sup - d_inf) / (t_sup - t_inf);
		distanceCoef = d_inf + (t - t_inf) * velocityCoef;
	}
	*pos = f->start + round(distanceCoef * f->distance);
	return true;
}
