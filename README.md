# SparMate 2.0

SparMate 2.0 is an AI-powered boxing sparring system that combines robotics, computer vision, and real-time decision logic to simulate a dynamic training partner.

It delivers adaptive strikes, detects defensive mistakes, and provides performance feedback for safer and more effective training.

---

## Overview

SparMate transforms traditional boxing training by replacing passive drills with an interactive system that reacts to the user in real time.

The system:
- Observes the user through a camera
- Detects guard weaknesses and openings
- Responds with targeted strikes using servo-driven arms
- Tracks performance throughout the session

---

## Features

### Adaptive Striking
- Servo-driven robotic arms
- Supports:
  - Straights
  - Hooks
  - Uppercuts
- Adjustable speed and difficulty
- Real-time reaction to user behavior

### Vision-Based Guard Detection
- Analyzes live camera input
- Detects:
  - Dropped hands
  - Open body
  - Poor guard positioning
- Triggers strikes based on detected weaknesses

### Feint and Punishment System
- Performs feints to simulate real opponents
- Follows with targeted strikes
- Encourages proper defensive habits

### Real-Time Feedback
- Tracks:
  - Hits landed
  - Hits received
  - Reaction performance
- Provides session scoring

### Performance Analytics
- Identifies:
  - Defensive gaps
  - Reaction delays
  - Consistency issues
- Enables measurable improvement over time

---

## Architecture

SparMate consists of three main components:

### 1. Vision Module
- Processes camera input
- Detects guard quality and exposed areas
- Outputs positional and defensive data

### 2. Decision Engine
- Interprets vision data
- Decides:
  - When to strike
  - What type of strike to use
  - Whether to feint
- Handles difficulty scaling

### 3. Hardware Control
- Controls servo motors
- Executes physical strikes
- Interfaces with microcontroller / SBC

---

## Hardware

Typical setup:
- Servo motors (multi-axis arms)
- Servo controller (e.g. PCA9685)
- Power system (buck converters, external supply)
- Structural frame + central target
- Camera module

---

## Training Modes

### Beginner
- Slower strikes
- Reduced punishment frequency
- Focus on basic guard

### Intermediate
- Mixed strike patterns
- Occasional feints
- Faster reactions required

### Advanced
- Aggressive punish logic
- Frequent feints
- Minimal reaction window

---

## Use Cases

- Solo boxing training
- Reaction time improvement
- Guard discipline development
- Robotics and AI experimentation
- Human-AI interaction research

---

## Getting Started

### Requirements
- Python environment
- Camera module
- Servo hardware setup

### Setup

```bash
# clone repo
git clone https://github.com/alekmiltenov/SparMate2.0

# install dependencies (example)
pip install -r requirements.txt
