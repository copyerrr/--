import os
import time
import threading
import numpy as np
import tensorflow as tf
import subprocess
import cv2
import requests
from datetime import datetime
from http.server import BaseHTTPRequestHandler, HTTPServer
from flask import Flask, request, send_from_directory, redirect

os.environ['TF_CPP_MIN_LOG_LEVEL'] = '3'
tf.config.threading.set_intra_op_parallelism_threads(1)
tf.config.threading.set_inter_op_parallelism_threads(1)

frame_lock = threading.Lock()
latest_frame = None
inference_result = None

global last_sent_time

last_sent_time = 0
cooldown = 10

app = Flask(__name__)

UPLOAD_FOLDER = "/home/PK/Desktop/uploaded_images"

os.makedirs(UPLOAD_FOLDER, exist_ok=True)

@app.route('/upload', methods=['POST'])

def upload_file():
    file = request.files['file']

    if file:
        filepath = os.path.join(UPLOAD_FOLDER, file.filename)
        file.save(filepath)
        return 'File received', 200

    return 'No file', 400

@app.route('/uploaded_images/')

def list_files():
    files = os.listdir(UPLOAD_FOLDER)
    files.sort(reverse=True)
    file_links = [f'<a href="/uploaded_images/view/{file}">{file}</a> | <a href="/delete/{file}">[delete]</a><br>' for file in files]

    return '<h2>list</h2>' + ''.join(file_links)

@app.route('/uploaded_images/view/<filename>')

def view_file(filename):
    return f'''
    <h2>{filename}</h2>
    <img src="/uploaded_images/{filename}" style="width:90%"><br><br>
    <a href="/uploaded_images/" style="font-size:20px; color:white; background-color:blue; padding:10px; text-decoration:none;">back</a>
    '''

@app.route('/uploaded_images/<filename>')

def uploaded_file(filename):
    return send_from_directory(UPLOAD_FOLDER, filename)

@app.route('/delete/<filename>', methods=['GET'])

def delete_file(filename):
    filepath = os.path.join(UPLOAD_FOLDER, filename)
    if os.path.exists(filepath):
        os.remove(filepath)
        
    return redirect("/uploaded_images/")

def run_upload_server():
    app.run(host="0.0.0.0", port=5000)

def start_camera():
    command = [
        "libcamera-vid",
        "-t", "0",
        "--width", "640",
        "--height", "480",
        "--framerate", "30",
        "--codec", "mjpeg",
        "-o", "udp://127.0.0.1:8554"
    ]

    return subprocess.Popen(command, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def load_model():
    model_dir = "/home/PK/Desktop/smoking-detection-main/trained_model_large_original_20000/saved_model"
    return tf.saved_model.load(model_dir)

def preprocess_frame(frame):
    image = cv2.cvtColor(frame, cv2.COLOR_BGR2RGB)
    image = cv2.resize(image, (640, 640))
    image = image.astype(np.float32) / 255.0
    image = np.transpose(image, (2, 0, 1))
    image = np.expand_dims(image, axis=0)

    return tf.convert_to_tensor(image, dtype=tf.float32)

def yolo_postprocess(output, conf_thresh=0.4, iou_thresh=0.5):
    boxes = output[..., 0:4]
    objectness = output[..., 4:5]
    class_probs = output[..., 5:]
    scores = objectness * class_probs
    boxes_xyxy = np.zeros_like(boxes)

    boxes_xyxy[..., 0] = boxes[..., 0] - boxes[..., 2] / 2
    boxes_xyxy[..., 1] = boxes[..., 1] - boxes[..., 3] / 2
    boxes_xyxy[..., 2] = boxes[..., 0] + boxes[..., 2] / 2
    boxes_xyxy[..., 3] = boxes[..., 1] + boxes[..., 3] / 2

    boxes_tensor = tf.convert_to_tensor(boxes_xyxy, dtype=tf.float32)
    scores_tensor = tf.convert_to_tensor(scores, dtype=tf.float32)

    selected_indices = tf.image.non_max_suppression(
        boxes_tensor, scores_tensor[:, 0],
        max_output_size=50,
        iou_threshold=iou_thresh,
        score_threshold=conf_thresh
    )

    selected_boxes = tf.gather(boxes_tensor, selected_indices).numpy()
    selected_scores = tf.gather(scores_tensor[:, 0], selected_indices).numpy()

    return selected_boxes, selected_scores

def inference_thread(model):
    global latest_frame, inference_result
    model_fn = model.signatures['serving_default']
    while True:
        frame_copy = None
        with frame_lock:
            if latest_frame is not None:
                frame_copy = latest_frame.copy()
                latest_frame = None

        if frame_copy is None:
            time.sleep(0.01)
            continue

        input_tensor = preprocess_frame(frame_copy)
        output = model_fn(images=input_tensor)
        inference_result = (frame_copy, output['output0'].numpy())

def draw_boxes(frame, boxes, scores):
    global last_sent_time
    detected = False
    h, w, _ = frame.shape
    for (x1, y1, x2, y2), score in zip(boxes, scores):
        if score >= 0.4:
            detected = True

        x1 = int(x1 / 640 * w)
        y1 = int(y1 / 640 * h)
        x2 = int(x2 / 640 * w)
        y2 = int(y2 / 640 * h)

        cv2.rectangle(frame, (x1, y1), (x2, y2), (0, 0, 255), 2)
        cv2.putText(frame, f"Smoking {score:.2f}", (x1, y1 - 10),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.8, (0, 0, 255), 2)

        if detected:
            now = time.time()
            if now - last_sent_time > cooldown:
                save_and_send(frame.copy())
                last_sent_time = now

def save_and_send(frame):
    now = datetime.now()
    filename = f"smoke_{now.year}_{now.month:02d}_{now.day:02d}_{now.hour:02d}_{now.minute:02d}_{now.second:02d}.jpg"
    filepath = f"/home/PK/Desktop/uploaded_images/{filename}"
    cv2.imwrite(filepath, frame)

    try:
        with open(filepath, 'rb') as f:
            requests.post("http://192.168.168.135:5000/upload", files={"file": f})

    except Exception as e:
        print("Failed to send:", e)

process = start_camera()

model = load_model()

cap = cv2.VideoCapture("udp://127.0.0.1:8554?fifo_size=1000000&overrun_nonfatal=1", cv2.CAP_FFMPEG)

cap.set(cv2.CAP_PROP_BUFFERSIZE, 1)

threading.Thread(target=inference_thread, args=(model,), daemon=True).start()
threading.Thread(target=run_upload_server, daemon=True).start()

while True:
    ret, frame = cap.read()
    if not ret:
        time.sleep(0.03)
        continue

    with frame_lock:
        if latest_frame is None:
            latest_frame = frame.copy()

    if inference_result is not None:
        _, result = inference_result
        boxes, scores = yolo_postprocess(result[0])
        draw_boxes(frame, boxes, scores)

    cv2.imshow("Smoking Detection", frame)

    if cv2.waitKey(1) & 0xFF == ord('q'):
        break

cap.release()
process.terminate()
cv2.destroyAllWindows()
