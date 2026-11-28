"""
Train a small Random Forest on the vibration CSVs and export it as a C header (model.h)
for the ESP32.

HOW TO RUN (Google Colab):
  1. Open colab.research.google.com -> New notebook
  2. Paste this whole file into ONE cell and press Run
  3. When asked, select ALL your data_*.csv files (Ctrl+A in the file picker)
  4. At the end, model.h is downloaded automatically
"""
import glob
import numpy as np
import pandas as pd
import matplotlib.pyplot as plt
from sklearn.ensemble import RandomForestClassifier
from sklearn.metrics import accuracy_score, confusion_matrix, classification_report
from sklearn.model_selection import train_test_split

FEATURES = ["rmsX", "rmsY", "rmsZ", "rmsTotal", "peak", "crest", "kurt", "zcr_hz"]
N_TREES = 8          # small on purpose: fits easily in ESP32 flash
MAX_DEPTH = 6

# ------------------------------------------------------------------ 1. load data
try:
    from google.colab import files
    uploaded = files.upload()
    paths = list(uploaded.keys())
    IN_COLAB = True
except ImportError:
    paths = glob.glob("data_*.csv")
    IN_COLAB = False

frames = []
for p in sorted(paths):
    if not p.endswith(".csv"):
        continue
    d = pd.read_csv(p)
    d["file"] = p
    frames.append(d)
    print(f"{p}: {len(d)} rows, label = {d['label'].iloc[0]}")

if not frames:
    raise SystemExit("No CSV files found. Upload your data_*.csv files.")

df = pd.concat(frames, ignore_index=True)
df = df.dropna(subset=FEATURES)
class_names = sorted(df["label"].unique())
label_to_idx = {c: i for i, c in enumerate(class_names)}
df["y"] = df["label"].map(label_to_idx)

print("\nRows per class:")
print(df["label"].value_counts().to_string())

# ------------------------------------------------------------------ 2. train/test split
# Best practice: test on a RECORDING the model never saw (the latest file of each class),
# because rows from the same recording look very similar to each other.
test_files = []
can_split_by_file = True
for c in class_names:
    fs = sorted(df[df["label"] == c]["file"].unique())
    if len(fs) < 2:
        can_split_by_file = False
        break
    test_files.append(fs[-1])

if can_split_by_file:
    test_mask = df["file"].isin(test_files)
    train_df, test_df = df[~test_mask], df[test_mask]
    print(f"\nTest set = latest recording of each class ({len(test_df)} rows)")
else:
    print("\nWARNING: some class has only one recording, so using a random split.")
    print("Accuracy will look better than it really is. Record a second round for an honest result.")
    train_df, test_df = train_test_split(df, test_size=0.25, stratify=df["y"], random_state=42)

X_train, y_train = train_df[FEATURES].values, train_df["y"].values
X_test, y_test = test_df[FEATURES].values, test_df["y"].values

# ------------------------------------------------------------------ 3. train + evaluate
model = RandomForestClassifier(
    n_estimators=N_TREES, max_depth=MAX_DEPTH, min_samples_leaf=5, random_state=42
)
model.fit(X_train, y_train)
pred = model.predict(X_test)
acc = accuracy_score(y_test, pred)
print(f"\nRandom Forest test accuracy: {acc * 100:.1f}%")
print(classification_report(y_test, pred, target_names=class_names, zero_division=0))

# Compare with the old fixed-threshold rule (it has no 'idle' class, so idle counts as 'normal')
def old_rule(row):
    if row["rmsTotal"] > 1.0 and row["crest"] > 3.0:
        return "looseness"
    if row["rmsTotal"] > 1.0:
        return "imbalance"
    return "normal"

old_pred = test_df.apply(old_rule, axis=1)
old_acc = (old_pred.values == test_df["label"].values).mean()
print(f"Old fixed-threshold accuracy on the same test data: {old_acc * 100:.1f}%")
print(f"-> Trained model is {100 * (acc - old_acc):+.1f} percentage points vs thresholds")

# Confusion matrix picture (use this in your presentation)
cm = confusion_matrix(y_test, pred)
fig, ax = plt.subplots(figsize=(5.5, 5))
ax.imshow(cm, cmap="Blues")
ax.set_xticks(range(len(class_names)))
ax.set_yticks(range(len(class_names)))
ax.set_xticklabels(class_names, rotation=30)
ax.set_yticklabels(class_names)
ax.set_xlabel("Predicted")
ax.set_ylabel("Actual")
ax.set_title(f"Confusion matrix (accuracy {acc * 100:.1f}%)")
for i in range(cm.shape[0]):
    for j in range(cm.shape[1]):
        ax.text(j, i, cm[i, j], ha="center", va="center",
                color="white" if cm[i, j] > cm.max() / 2 else "black")
plt.tight_layout()
plt.savefig("confusion_matrix.png", dpi=150)
plt.show()

# Which features matter most
imp = sorted(zip(FEATURES, model.feature_importances_), key=lambda t: -t[1])
print("\nFeature importance:")
for name, v in imp:
    print(f"  {name:10s} {v:.3f}")

# ------------------------------------------------------------------ 4. final model on ALL data
final = RandomForestClassifier(
    n_estimators=N_TREES, max_depth=MAX_DEPTH, min_samples_leaf=5, random_state=42
)
final.fit(df[FEATURES].values, df["y"].values)

# ------------------------------------------------------------------ 5. export to C
def tree_to_c(est, idx):
    t = est.tree_

    def rec(node, indent):
        pad = "  " * indent
        if t.feature[node] == -2:                      # leaf
            return f"{pad}return {int(np.argmax(t.value[node][0]))};\n"
        f, thr = t.feature[node], t.threshold[node]
        s = f"{pad}if (f[{f}] <= {thr:.6f}f) {{\n"
        s += rec(t.children_left[node], indent + 1)
        s += f"{pad}}} else {{\n"
        s += rec(t.children_right[node], indent + 1)
        s += f"{pad}}}\n"
        return s

    return f"static int tree{idx}(const float *f) {{\n" + rec(0, 1) + "}\n\n"

n_classes = len(class_names)
code = "// Auto-generated by train_model.py - do not edit by hand\n#pragma once\n\n"
code += "// Feature order (must match the sketch):\n"
code += "//   " + ", ".join(f"f[{i}]={n}" for i, n in enumerate(FEATURES)) + "\n\n"
code += f"#define NUM_CLASSES {n_classes}\n#define NUM_TREES {N_TREES}\n"
code += "static const char* CLASS_NAMES[NUM_CLASSES] = {" + ", ".join(f'"{c}"' for c in class_names) + "};\n\n"
for i, est in enumerate(final.estimators_):
    code += tree_to_c(est, i)
code += "static int predictClass(const float *f, float *confidence) {\n"
code += f"  int votes[NUM_CLASSES] = {{0}};\n"
for i in range(N_TREES):
    code += f"  votes[tree{i}(f)]++;\n"
code += "  int best = 0;\n"
code += "  for (int c = 1; c < NUM_CLASSES; c++) if (votes[c] > votes[best]) best = c;\n"
code += "  *confidence = votes[best] / (float)NUM_TREES;\n"
code += "  return best;\n}\n"

with open("model.h", "w") as fh:
    fh.write(code)

nodes = sum(e.tree_.node_count for e in final.estimators_)
print(f"\nSaved model.h  ({len(code) / 1024:.1f} KB of source, {nodes} tree nodes, classes = {class_names})")

if IN_COLAB:
    files.download("model.h")
    files.download("confusion_matrix.png")
