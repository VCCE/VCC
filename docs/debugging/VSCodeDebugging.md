<style>
body {
  margin: 0;
  margin-left: 240px;
  padding: 50px;
  font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif;
  font-size: 16px;
  line-height: 1.6;
  color: #24292e;
}

.toc-sidebar {
  position: fixed;
  top: 0;
  left: 0;
  width: 220px;
  height: 100vh;
  overflow-y: auto;
  padding: 20px 16px;
  border-right: 1px solid #e0e0e0;
  background: #f8f9fa;
  font-size: 0.82em;
  line-height: 1.6;
}

.toc-sidebar strong {
  display: block;
  margin-bottom: 10px;
  font-size: 1.1em;
}

.toc-sidebar ul {
  list-style: none;
  padding: 0;
  margin: 0;
}

.toc-sidebar li {
  margin: 4px 0;
}

.toc-sidebar a {
  text-decoration: none;
  color: #444;
}

.toc-sidebar a:hover {
  color: #000;
  text-decoration: underline;
}

:not(pre):not(.hljs) > code {
  display: inline-block;
  color: #c7254e;
  background-color: #fbe8e9;
  border: 1px solid #eee;
  border-radius: 6px;
  padding: 1px 4px;
}   

pre {
  border: 1px solid #ccc;
  border-radius: 10px;
  padding: 12px 16px;
  line-height: 1.2;
  background-color: #f4f4f4;
  overflow-x: auto;
}

pre code {
  color: #2d2d2d;
  tab-size: 4;
}   

.toc-sidebar > ul > li > a {
  font-weight: bold;
}

.toc-sidebar ul ul {
  padding-left: 14px;
  margin-top: 2px;
}

.toc-sidebar ul ul li {
  font-size: 0.92em;
}	

img {
  max-width: 100%;
  height: auto;
}

table {
  width: 100%;
  border-collapse: collapse;
  border: 2px solid #white;
}

th {
  background-color: #e0e0e0;
  font-weight: bold;
}

th, td {
  border: 1px solid #white;
  padding: 8px 12px;
  text-align: left;
}

tr:nth-child(even) {
  background-color: #f5f5f5;
}

tr:nth-child(odd) {
  background-color: #fff;
}
</style>


<nav class="toc-sidebar">
  <strong>Contents</strong>
  <ul>
    <li><a href="#installation">Installation</a>
      <ul>
        <li><a href="#1-install-lwtools">1. Install Lwtools</a></li>
        <li><a href="#2-install-visual-studio-code">2. Install Visual Studio Code</a></li>
        <li><a href="#3-install-the-visual-studio-code-extension">3. Install the Extension</a></li>
        <li><a href="#4-open-an-assembly-project">4. Open an Assembly Project</a></li>
        <li><a href="#5-create-a-launchjson">5. Create a launch.json</a></li>
        <li><a href="#6-customize-launchjson">6. Customize launch.json</a></li>
        <li><a href="#7-next-step">7. Next Step</a></li>
      </ul>
    </li>
    <li><a href="#usage">Usage</a>
      <ul>
        <li><a href="#launchjson-options">Launch.json Options</a></li>
        <li><a href="#keyboard-shortcuts">Keyboard Shortcuts</a></li>
      </ul>
    </li>
    <li><a href="#example">Example</a>
      <ul>
        <li><a href="#1-create-mainasm">1. Create main.asm</a></li>
        <li><a href="#2-write-some-code">2. Write some code</a></li>
        <li><a href="#3-make">3. Make</a></li>
        <li><a href="#4-build">4. Build</a></li>
        <li><a href="#5-build-continued">5. Build, continued</a></li>
        <li><a href="#6-activate-debug-server">6. Activate Debug Server</a></li>
        <li><a href="#7-debugging">7. Debugging</a></li>
        <li><a href="#8-automate-building">8. Automate Building</a></li>
      </ul>
    </li>
    <li><a href="#projects">Projects</a>
      <ul>
        <li><a href="#wargame-3">Wargame 3</a></li>
        <li><a href="#burger-time">Burger Time</a></li>
      </ul>
    </li>
  </ul>
</nav>


# CoCo 3 Development with VS Code & VCC

Written by Craig Allsop - 2026

## Overview

This document described how to use **Visual Studio Code** as a debugger with **VCC** (Virtual Color Computer) to develop and debug DECB programs.

## Contents

- [Installation](#installation) - The installation and setup information.
- [Usage](#usage) - Usage information.
- [Example](#example) - A simple example.
- [Projects](#projects) - Usage by other projects.


<hr>
<p align="center">
  <sub><sup>Written by Craig Allsop · Updated 2026-11-27 · <a href="#">Back to top</a></sup></sub>
</p>



<div class="page"></div>

:[Installation](Installation.md)

<div class="page"></div>

:[Usage](Usage.md)

<div class="page"></div>

:[Example](Example.md)

<div class="page"></div>

:[Projects](Projects.md)

