#!/usr/bin/env python3
"""Build the fixed 3D tree model. Requires NumPy. Firmware uses the generated header."""
# SPDX-License-Identifier: GPL-3.0-only
from itertools import product
from math import cos, pi, sin
from pathlib import Path
import random

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "firmware/src/app/cherry_model.inc"
rng = random.Random(34305)
TAU = 2 * pi


def path(nodes, count=7):
    """Interpolate through shared skeleton joints, including each node radius."""
    v = np.array(nodes, dtype=float)
    pts = []
    for i in range(len(v) - 1):
        a, b, c, d = v[max(0, i-1)], v[i], v[i+1], v[min(len(v)-1, i+2)]
        for step in range(count):
            t = step/count
            pts.append(.5*((2*b)+(-a+c)*t+(2*a-5*b+4*c-d)*t*t+(-a+3*b-3*c+d)*t**3))
    return np.array(pts + [v[-1]])


trunk = [(-10, -2, 4, 8.2), (-6, 13, 2, 6.6), (-3, 30, 2, 5.6),
         (-6, 47, 1, 4.9), (0, 63, 0, 4.3), (3, 78, -2, 3.7),
         (2, 91, 0, 3.0), (6, 105, 5, 2.4), (8, 117, 6, 1.35)]
# Endpoints spiral around the stem at successively higher elevations.
limbs = [
    [trunk[3][:3], (-15,56,10), (-33,64,22), (-54,64,32)],
    [trunk[3][:3], (10,53,-8), (29,65,-28), (44,79,-49)],
    [trunk[4][:3], (-12,76,-8), (-32,87,-13), (-63,93,-24)],
    [trunk[5][:3], (15,86,3), (37,95,14), (65,103,24)],
    [trunk[5][:3], (-3,97,7), (-17,110,32), (-28,119,46)],
    [trunk[6][:3], (-9,108,-12), (-15,122,-35), (-29,130,-52)],
    [trunk[7][:3], (16,116,-1), (34,128,-10), (43,143,-12)],
    [trunk[8][:3], (8,131,14), (-2,140,22), (-10,153,23)]
]
roots = []
for i, (length, bend) in enumerate([(25, 1), (21,-2), (28,2), (19, -1), (29,-3), (22,2), (19,-4)]):
    a = (i+.35)*TAU/7
    roots.append([(-8,9,3,5.2),
                  (-9+6*cos(a),4.5,4+6*sin(a),3.6),
                  (-10+length*.57*cos(a+.06),.8,4+length*.57*sin(a+.06),2.1),
                  (-10+length*cos(a+.05*bend),-1.8,4+length*sin(a+.05*bend),.45)])

# Smoothly union the signed-distance fields of the tapered skeleton segments,
# then contour the zero level set. The roots and every scaffold share vertices.
spacing = 2.05
origin = np.array([-80., -6., -65.])
axes = tuple(np.arange(origin[i], mx, spacing) for i, mx in enumerate((77, 161, 62)))
shape = tuple(len(a) for a in axes)
field = np.full(shape, 100., dtype=float)
for curve, smooth in [(trunk,2.2)]+[(r,3.0) for r in roots]+[
        ([(*p, rad) for p, rad in zip(l, (3.9 if i<4 else 2.85, 2.8, 1.9, 1.34))],2.8)
        for i,l in enumerate(limbs)]:
    pts = path(curve)
    pad = max(pts[:,3])+smooth+spacing*3
    sl = tuple(slice(max(0,int((pts[:,i].min()-pad-origin[i])/spacing)),
                     min(shape[i],int((pts[:,i].max()+pad-origin[i])/spacing)+2)) for i in range(3))
    xx,yy,zz = np.ix_(*(a[s] for a,s in zip(axes,sl)))
    dist = np.full(tuple(s.stop-s.start for s in sl), 100.)
    for first, last in zip(pts,pts[1:]):
        dx,dy,dz = last[:3]-first[:3]
        px,py,pz = xx-first[0], yy-first[1], zz-first[2]
        t = np.clip((px*dx+py*dy+pz*dz)/(dx*dx+dy*dy+dz*dz), 0, 1)
        seg = np.sqrt((px-dx*t)**2+(py-dy*t)**2+(pz-dz*t)**2) - (first[3]+t*(last[3]-first[3]))
        np.minimum(dist,seg,out=dist)
    old = field[sl]
    h = np.maximum(smooth-np.abs(dist-old),0)/smooth
    field[sl] = np.minimum(dist,old)-h*h*smooth*.25
field = np.maximum(field, -.15 - axes[1][None,:,None])
corners = list(product((0,1),repeat=3))
edges = [(np.array(a),np.array(b)) for i,a in enumerate(corners) for b in corners[i+1:] if sum(abs(u-v) for u,v in zip(a,b))==1]
sign = field < 0
low = sign[:-1,:-1,:-1]
active = np.zeros_like(low)
for x,y,z in corners:
    active |= low != sign[x:x+low.shape[0], y:y+low.shape[1], z:z+low.shape[2]]
vertices, faces, vindex = [], [], {}
for cell in np.argwhere(active):
    hits = []
    for e0,e1 in edges:
        p,q = cell+e0,cell+e1
        f,g = field[tuple(p)], field[tuple(q)]
        if (f<0)!=(g<0):
            hits.append(p+(q-p)*(f/(f-g)))
    vindex[tuple(cell)] = len(vertices)
    vertices.append((np.mean(hits,axis=0)*spacing)+origin)
for a in range(3):
    b,c = (a+1)%3,(a+2)%3
    inside = [slice(None)]*3
    beyond = list(inside)
    inside[a],beyond[a] = slice(None,-1),slice(1,None)
    for p in np.argwhere(sign[tuple(inside)] != sign[tuple(beyond)]):
        pb, pc = p.copy(),p.copy()
        pb[b]-=1
        pc[c]-=1
        ids = [vindex[tuple(v)] for v in (p,pb,pb+pc-p,pc)]
        if not sign[tuple(p)]: ids.reverse()
        faces.extend([(ids[0],ids[1],ids[2]),(ids[0],ids[2],ids[3])])

verts = np.array(vertices)
# A narrow natural bark palette, lit in world space. Compute normals shared
# between faces so the color also flows over the unions.
normals = np.zeros_like(verts)
for f in faces:
    n = np.cross(verts[f[1]]-verts[f[0]],verts[f[2]]-verts[f[0]])
    for v in f: normals[v] += n
normals /= np.maximum(np.linalg.norm(normals,axis=1),.0001)[:,None]
light = np.array([-.42,.76,.53])
shade = np.clip((normals @ light)*.58+.40,0,1)
# Coarse quantization gives subtle warm bark strokes along the direction of growth.
rough = (np.sin(verts[:,0]*2.4+verts[:,1]*.19+verts[:,2])*.035)
shade = np.uint8(np.clip((shade+rough)*15,0,15))

twigs, clusters, targets = [], [], []
def twig(a,b,branch,weight_a,weight_b,radius):
    twigs.append((a,b,branch,weight_a,weight_b,radius))

def plume(center, branch, weight, scale):
    # Air between small groups lets individual twigs and light pass through.
    for _ in range(rng.randint(16,25)):
        dx,dy,dz = np.array([rng.gauss(0,1) for _ in range(3)])*.95
        dx,dy,dz = (float(np.clip(v,-2,2)) for v in (dx,dy,dz))
        pos = np.array(center)+[dx*4.45*scale,dy*3.15*scale,dz*4.4*scale]
        tone = int(np.clip(3.5+dy*1.2-.24*dx+rng.uniform(-2.1,2.3),0,7))
        size = rng.uniform(1.25,2.85)*scale
        style = 8 if rng.random()<.059 else rng.choice([0,1,2,3])
        clusters.append((pos, branch,weight,tone, size,style))

for i, limb in enumerate(limbs):
    a,b,c,d = map(np.array,limb)
    direction = d-c
    direction = np.array([direction[0],0,direction[2]],dtype=float)
    direction /= np.linalg.norm(direction)
    lateral = np.array([-direction[2],0,direction[0]])
    p = path([(*v,0) for v in limb])
    for j in range(8):
        # First forks start on the scaffold well before its tip.
        t = j/7
        at = p[min(len(p)-1,round((.40+.59*t)*(len(p)-1)))][:3]
        out = (8+9*t)*direction + (1 if j%2 else -1)*rng.uniform(8,21)*lateral
        end = at+out+[0,rng.uniform(7,16),0]
        mid = at+out*.53+[0,rng.uniform(2,6),0]
        twig(at,mid,i,0,50,1.1)
        twig(mid,end,i,50,145,.75)
        for k in range(3):
            s = .3+.32*k
            start = mid+(end-mid)*s
            v = end + direction*rng.uniform(-5,6) + lateral*rng.uniform(-6,6) + [0,rng.uniform(-2,6),0]
            twig(start,v,i,int(50+95*s),210,.46)
            plume(v,i,210,rng.uniform(.80,1.18))
        if j==5: targets.append((end+np.array([0,3,0]),i))
# Some sparse single buds remain beyond the dense bunches.
colors = [(45,43,49),(49,45,49),(52,46,49),(55,47,50),(59,49,51),(62,51,51),
          (66,54,53),(70,56,54),(74,60,56),(78,62,58),(84,67,61),(91,73,65),
          (98,78,70),(105,86,75),(114,94,82),(122,102,87)]
def ints(row): return ",".join(str(int(v)) for v in row)
def write_rows(stream,decl,rows):
    stream.write("static const "+decl+"[] = {\n")
    line = []
    for row in rows:
        line.append("{"+ints(row)+"}")
        if len(line)==5:
            stream.write("  "+",".join(line)+",\n"); line=[]
    if line: stream.write("  "+",".join(line)+",\n")
    stream.write("};\n")
with OUT.open("w") as f:
    f.write("/* SPDX-License-Identifier: GPL-3.0-only\n * Generated by tools/make_cherry_tree.py. Coordinates are quarter world units. */\n")
    write_rows(f,"WoodVertex wood_vertices", [(*np.rint(v*4),s) for v,s in zip(verts,shade)])
    write_rows(f,"Face wood_faces",faces)
    write_rows(f,"Twig twigs",[(*np.rint(a*4),*np.rint(b*4),i,wa,wb,round(r*10)) for a,b,i,wa,wb,r in twigs])
    write_rows(f,"Flower flowers",[(*np.rint(p*4),i,w,c,round(s*8),st) for p,i,w,c,s,st in clusters])
    write_rows(f,"World canopy_targets",[np.rint(p*4) for p,i in targets])
    write_rows(f,"Color wood_colors",colors)
    f.write("static const int16_t sine_table[257] = {\n"+ints(round(sin(k*TAU/256)*16384) for k in range(257))+"\n};\n")
print(f"{len(verts)} vertices, {len(faces)} faces, {len(twigs)} twigs, {len(clusters)} flowers")
print("Trigger points (x, y, z)", [np.rint(p).astype(int).tolist() for p,_ in targets])
