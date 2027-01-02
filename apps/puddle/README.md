<!-- Improved compatibility of back to top link: See: https://github.com/othneildrew/Best-README-Template/pull/73 -->
<a id="readme-top"></a>

<!-- PROJECT SHIELDS -->
<!--
*** I'm using markdown "reference style" links for readability.
*** Reference links are enclosed in brackets [ ] instead of parentheses ( ).
*** See the bottom of this document for the declaration of the reference variables
*** for contributors-url, forks-url, etc. This is an optional, concise syntax you may use.
*** https://www.markdownguide.org/basic-syntax/#reference-style-links
-->
[![Contributors][contributors-shield]][contributors-url]
[![Forks][forks-shield]][forks-url]
[![Stargazers][stars-shield]][stars-url]
[![Issues][issues-shield]][issues-url]
[![MPL 2.0 License][license-shield]][license-url]



<!-- PROJECT LOGO -->
<br />
<div align="center">
  <a href="https://github.com/ezp2p/puddle">
    <img src="images/logo.svg" alt="Logo" width="80" height="80">
  </a>

  <h3 align="center">Puddle</h3>

  <p align="center">
    A simple self hosted chat with no servers in the middle.
  </p>
</div>



<!-- TABLE OF CONTENTS -->
<details>
  <summary>Table of Contents</summary>
  <ol>
    <li>
      <a href="#about-the-project">About The Project</a>
      <ul>
        <li><a href="#built-with">Built With</a></li>
      </ul>
    </li>
    <li>
      <a href="#getting-started">Getting Started</a>
      <ul>
        <li><a href="#prerequisites">Prerequisites</a></li>
        <li><a href="#installation">Installation</a></li>
      </ul>
    </li>
    <li><a href="#usage">Usage</a></li>
    <li><a href="#roadmap">Roadmap</a></li>
    <li><a href="#contributing">Contributing</a></li>
    <li><a href="#license">License</a></li>
    <li><a href="#contact">Contact</a></li>
    <li><a href="#acknowledgments">Acknowledgments</a></li>
  </ol>
</details>



<!-- ABOUT THE PROJECT -->
## About The Project

[![Puddle demo][product-screenshot]](images/demo.mov)

Puddle allows you to run your own chats directly on your computer without any 
servers inbetween.

You add your friends directly by their IP and port, and chat over the internet 
the way chat was originally intended to run.

Getting starts is as simple as running the app on your computer and forwarding a
port.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

### Built With

* [![C++][C-lang]][C-url]
* [![Qt][Qt-badge]][Qt-url]
* [![OpenSSL][OpenSSL-badge]][OpenSSL-url]
* [![libyaml][libyaml-badge]][libyaml-url]
* [![CMake][CMake-badge]][CMake-url]

The core (storage, identity, streams, the HTTPS server) is C++20 on 
OpenSSL 3, shared by `puddled`, the headless Puddle, and by the desktop app, 
which is Qt 6 (Quick/QML). Configuration and profiles are YAML, read with 
libyaml. Calls ([design](https://www.ezp2p.org/wiki/puddle/design/calls/)) use libdatachannel for WebRTC; without it 
everything else still builds, and the Puddle has no calls. The app plays 
and records a call's sound with Qt Multimedia and libopus, and cancels echo 
with webrtc-audio-processing (or speexdsp, where that isn't packaged); 
its video is H.264 with OpenH264.

<p align="right">(<a href="#readme-top">back to top</a>)</p>



<!-- GETTING STARTED -->
## Getting Started

Getting started is as simple as downloading the app from [our releases][releases-url] and running it: Windows, macOS
and Linux (an AppImage, or packages for Debian, Fedora and Arch with a [repository](https://www.ezp2p.org/wiki/puddle/releases/#linux-package-repositories) that keeps them up to date), or `puddled` alone for a server. The newest build of `dev`, untested beyond the automated tests,
is always at [dev-build](https://github.com/ezp2p/puddle/releases/tag/dev-build). See [Builds and releases](https://www.ezp2p.org/wiki/puddle/releases/).

You can preconfigure with the configuration file.

### Prerequisites

TBD

You'll need Qt headers to run though.

### Installation

There are no official installation steps just yet. We just ship compiled 
binaries for you to run.

To run the headless Puddle in Docker, take [compose.yaml](compose.yaml) and [.env.example](.env.example) (as `.env`),
and see [Docker](https://www.ezp2p.org/wiki/puddle/docker/) on the wiki:

```sh
head -c 32 /dev/urandom | base64 > puddle-unlock.secret   # once: the secret that unlocks it (keep a copy)
docker compose up -d                      # with PUDDLE_ADVERTISE set in .env
docker exec -it puddle puddled --init     # once: shows your recovery phrase, then the Puddle starts
```

Everything a Puddle keeps is encrypted. The desktop app keeps its key in the system's keychain, or asks you to choose a
passphrase; a headless one unlocks with a container secret or asks for its passphrase in the terminal. Your recovery
phrase always unlocks it too.

<p align="right">(<a href="#readme-top">back to top</a>)</p>



<!-- USAGE EXAMPLES -->
## Usage

TBD


<!-- ROADMAP -->
## Roadmap

What is planned, under way and done is on the [ezp2p project board](https://github.com/orgs/ezp2p/projects/1). How
Puddle is designed is on the [wiki](https://www.ezp2p.org/wiki/puddle/design/), with the [decisions](https://www.ezp2p.org/wiki/decisions/) made along the way.

<p align="right">(<a href="#readme-top">back to top</a>)</p>



<!-- CONTRIBUTING -->
## Contributing

Per Sloporations corporate policies, we only accept AI slop as contributions.
If you do hand write code, please pass it through an LLM for slopification.

There are no hard rules on contributions however if you have stumbled upon this 
project and wish to contribute code, please do be advised that token usage for 
this project is signficantly higher than most typical projects.

This project alone has consumed some 60% of my weekly token usage in about three 
days. I had to switch to Sonnet and start limiting my usage.



<!-- LICENSE -->
## License

Distributed under the Mozilla Public License 2.0. See [LICENSE.txt](../../LICENSE.txt). Third-party code keeps its own
licence.

<p align="right">(<a href="#readme-top">back to top</a>)</p>



<!-- CONTACT -->
## Contact

Just create Github issues.

<p align="right">(<a href="#readme-top">back to top</a>)</p>


<!-- MARKDOWN LINKS & IMAGES -->
<!-- https://www.markdownguide.org/basic-syntax/#reference-style-links -->
[contributors-shield]: https://img.shields.io/github/contributors/ezp2p/puddle.svg?style=for-the-badge
[contributors-url]: https://github.com/ezp2p/puddle/graphs/contributors
[forks-shield]: https://img.shields.io/github/forks/ezp2p/puddle.svg?style=for-the-badge
[forks-url]: https://github.com/ezp2p/puddle/network/members
[stars-shield]: https://img.shields.io/github/stars/ezp2p/puddle.svg?style=for-the-badge
[stars-url]: https://github.com/ezp2p/puddle/stargazers
[issues-shield]: https://img.shields.io/github/issues/ezp2p/puddle.svg?style=for-the-badge
[issues-url]: https://github.com/ezp2p/puddle/issues
[license-shield]: https://img.shields.io/github/license/ezp2p/puddle.svg?style=for-the-badge
[license-url]: https://github.com/ezp2p/puddle/blob/dev/LICENSE.txt
[product-screenshot]: images/logo.svg
[C-lang]: https://img.shields.io/badge/C%2B%2B20-00599C?style=for-the-badge&logo=cplusplus&logoColor=white
[C-url]: https://en.cppreference.com/w/cpp/20
[Qt-badge]: https://img.shields.io/badge/Qt_6-41CD52?style=for-the-badge&logo=qt&logoColor=white
[Qt-url]: https://www.qt.io/
[OpenSSL-badge]: https://img.shields.io/badge/OpenSSL_3-721412?style=for-the-badge&logo=openssl&logoColor=white
[OpenSSL-url]: https://www.openssl.org/
[libyaml-badge]: https://img.shields.io/badge/libyaml-555555?style=for-the-badge
[libyaml-url]: https://pyyaml.org/wiki/LibYAML
[CMake-badge]: https://img.shields.io/badge/CMake-064F8C?style=for-the-badge&logo=cmake&logoColor=white
[CMake-url]: https://cmake.org/
