# Real-time Face Recognition Stream

This project implements real-time face detection and recognition using MediaPipe and TensorFlow Lite, streamed over a web interface.

## Setup

1. Install dependencies:
   ```bash
   pip install -r requirements.txt
   ```

2. Run the streaming face recognition:
   ```bash
   python face_detection.py
   ```

3. Open your browser to `http://localhost:5000` to view the stream.

## Usage

- The web app streams real-time video from the webcam with face detection.
- Recognized faces are labeled with their name.
- To add known faces, modify the script or add an endpoint (currently not implemented for web).

Tips to improve recognition accuracy:
- Capture more enrollment samples: In the UI, set the "samples" field to a higher number (e.g., 16 or 32) when enrolling a name.
- Use different lighting and angles during enrollment so the model can generalize across poses.
- Lower the matching threshold to increase recall or increase to reduce false positives. Use the `/evaluate` endpoint to tune:
   - Example: POST to `/evaluate?n=20&t=0.6` to run 20 trials with threshold 0.6.
- Prefer using a TFLite embedding model (MobileFaceNet/FaceNet) named `models/face_embedding.tflite` — the app automatically uses it if present and that significantly improves accuracy.
- For production quality, convert and use a pre-trained face embedding model (ArcFace/MobileFaceNet) as a TFLite model and place it in the models directory.

## Notes

- Uses MediaPipe's face detection model (TensorFlow Lite).
- Recognition is based on face landmarks comparison.
- For better recognition, consider using a proper face embedding model.
 - You can switch to a TFLite embedding model (MobileFaceNet) for much higher accuracy as described above.