"""Discrete-time LQR gains for the KEEL cart-pole. Pure Python, no dependencies.

The plant model matches host/plant.mjs (the classic cart-pole equations, pole
treated as a uniform rod with half-length L). It is linearised about upright,
discretised with a zero-order hold at the controller period, and the gain K
comes from iterating the discrete Riccati equation to convergence.
Output: the gains used by qnx/keel_ctl.c (u = -K x, x = [x, x_dot, theta, theta_dot]).
"""
import math

M, m, L, g = 1.0, 0.25, 0.5, 9.81   # cart kg, pole kg, pole half-length m, gravity
DT = 0.005                          # controller period, 200 Hz
Q = [10.0, 1.0, 120.0, 4.0]         # state weights
R = 0.08                            # force weight

def mat(r, c, v=0.0): return [[v] * c for _ in range(r)]
def mul(A, B): return [[sum(A[i][k] * B[k][j] for k in range(len(B))) for j in range(len(B[0]))] for i in range(len(A))]
def add(A, B): return [[A[i][j] + B[i][j] for j in range(len(A[0]))] for i in range(len(A))]
def scale(A, s): return [[a * s for a in row] for row in A]
def T(A): return [list(r) for r in zip(*A)]
def eye(n): return [[1.0 if i == j else 0.0 for j in range(n)] for i in range(n)]

# Continuous linearisation (theta = 0 is upright).
den = L * (4.0 / 3.0 - m / (M + m))
a_tt = g / den                      # d(theta_dd)/d(theta)
b_t = -1.0 / ((M + m) * den)        # d(theta_dd)/dF
a_xt = -m * L * a_tt / (M + m)      # d(x_dd)/d(theta)
b_x = (1.0 - m * L * b_t) / (M + m) # d(x_dd)/dF
Ac = [[0, 1, 0, 0], [0, 0, a_xt, 0], [0, 0, 0, 1], [0, 0, a_tt, 0]]
Bc = [[0], [b_x], [0], [b_t]]

# Zero-order hold: Ad = exp(Ac dt), Bd = (int_0^dt exp(Ac s) ds) Bc, by Taylor series.
Ad, S, term = eye(4), scale(eye(4), DT), eye(4)
for k in range(1, 30):
    term = scale(mul(term, Ac), DT / k)
    Ad = add(Ad, term)
    S = add(S, scale(term, DT / (k + 1)))
Bd = mul(S, Bc)

Qm = [[Q[i] if i == j else 0.0 for j in range(4)] for i in range(4)]
P = [row[:] for row in Qm]
for _ in range(20000):
    BtP = mul(T(Bd), P)
    s = R + mul(BtP, Bd)[0][0]
    K = scale(mul(BtP, Ad), 1.0 / s)
    # Joseph form P = Q + K'RK + (A-BK)'P(A-BK), symmetrised: numerically stable.
    Acl_ = add(Ad, scale(mul(Bd, K), -1.0))
    Pn = add(add(Qm, scale(mul(T(K), K), R)), mul(mul(T(Acl_), P), Acl_))
    Pn = [[0.5 * (Pn[i][j] + Pn[j][i]) for j in range(4)] for i in range(4)]
    if max(abs(Pn[i][j] - P[i][j]) for i in range(4) for j in range(4)) < 1e-9 * max(1.0, abs(Pn[0][0])):
        P = Pn
        break
    P = Pn

# Closed-loop spectral radius (must be < 1) by power iteration on Ad - Bd K.
Acl = add(Ad, scale(mul(Bd, K), -1.0))
v = [[1.0], [0.3], [-0.2], [0.1]]
for _ in range(4000):
    v = mul(Acl, v)
    n = math.sqrt(sum(x[0] ** 2 for x in v))
    v = [[x[0] / n] for x in v]
rho = math.sqrt(sum(x[0] ** 2 for x in mul(Acl, v)))

print("K = {%.6f, %.6f, %.6f, %.6f}" % tuple(K[0]))
print("closed-loop spectral radius ~ %.5f (stable if < 1)" % rho)
