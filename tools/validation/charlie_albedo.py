"""Generate the directional albedo used by the Charlie sheen layer in pbr.slang.

Integrate the correlated Smith reference in double precision. The incident
and outgoing directions are above a flat surface. Exploit azimuth symmetry
and use Gauss-Legendre quadrature on each axis. Requires NumPy.
"""
import numpy as np


def nodes(count):
    x, w = np.polynomial.legendre.leggauss(count)
    return (x + 1) / 2, w / 2


def projected_area(mu, exponent):
    # Integrate the back-facing projected area over half-vector cosine u.
    # For u > sin(theta) no azimuth is back-facing. Add half the signed
    # area so the two directions together include the constant in Smith G2.
    x, weights = nodes(96)
    s = np.sqrt(1 - mu**2)
    u = s[..., None] * x
    angle = np.arccos(mu[..., None] * x / np.sqrt(1 - u**2))
    negative = s[..., None] * np.sqrt(1 - x**2) - mu[..., None] * u * angle
    return mu / 2 + (exponent + 2) * s / np.pi * (
        negative * (1 - u**2)**(exponent / 2) @ weights)


def albedo(roughness, views, count=128):
    n = 1 / roughness**2
    z, w = nodes(count)
    l = z[:, None]
    projected = projected_area(z, n)[:, None]
    v_area = projected_area(views, n)
    result = []
    for v, area in zip(views, v_area):
        vl = v * l + np.sqrt((1 - v*v) * (1 - l*l)) * np.cos(np.pi * z)
        nh2 = (v + l)**2 / (2 * (1 + vl))
        density = (n + 2) * np.maximum(0, 1 - nh2)**(n / 2)
        result.append(w @ (density * l / (4 * (area*l + projected*v))) @ w)
    return np.array(result)


def table():
    # Round up for substrate allocation. Check between knots too, since
    # linear interpolation can underestimate the energy of a concave lobe.
    subdivision = 4
    t = np.linspace(0, 1, 15 * subdivision + 1)
    x = t * (0.25 + 0.75 * t)
    reference = np.array([albedo(r, np.minimum(1, r*x / (1 + r - x)))
                          for r in np.linspace(.07, 1, len(x))])
    assert np.all((reference >= 0) & (reference <= 1.00001))
    reference = np.minimum(1, reference)
    data = np.ceil(reference[::subdivision, ::subdivision] * 255)
    for (i, j), target in np.ndenumerate(reference):
        row, col = min(i // subdivision, 14), min(j // subdivision, 14)
        u, v = i / subdivision - row, j / subdivision - col
        weights = np.outer([1-u, u], [1-v, v])
        block = data[row:row+2, col:col+2]
        while np.sum(weights * block) + 1e-7 < target * 255:
            choices = np.where(block < 255, weights, 0)
            assert choices.max() > 0
            block.flat[choices.argmax()] += 1
    return data.astype('u1')


if __name__ == "__main__":
    for i, row in enumerate(table()):
        data = row.tobytes()
        words = [int.from_bytes(data[j:j+4], 'little') for j in range(0, len(data), 4)]
        print(f"        case {i}:" if i < 15 else "        default:")
        print("            return uint4(" + ", ".join(f"0x{x:08x}u" for x in words) + ");")
