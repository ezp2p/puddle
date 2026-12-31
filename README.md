<!-- Improved compatibility of back to top link: See: https://github.com/othneildrew/Best-README-Template/pull/73 -->
<a id="readme-top"></a>

<!-- PROJECT LOGO -->
<div align="center">
  <a href="https://github.com/ezp2p/puddle">
    <img src="images/logo.svg" alt="Logo" width="80" height="80">
  </a>

  <h3 align="center">Puddle</h3>

  <p align="center">
    A simple self hosted chat with no servers in the middle.
  </p>

  <!-- PROJECT SHIELDS -->
  <p>
    [![Contributors][contributors-shield]][contributors-url]
    [![Forks][forks-shield]][forks-url]
    [![Stargazers][stars-shield]][stars-url]
    [![Issues][issues-shield]][issues-url]
    [![Unlicense License][license-shield]][license-url]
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

### Puddle

[![Puddle demo][product-screenshot]](images/demo.mov)

Puddle allows you to run your own chats directly on your computer without any 
servers inbetween.

- **No Accounts**: your profile lives entirely on your computer
- **No Central Server**: you connect to one another directly
- **Fully Encrypted**: all of your data is encrypted end-to-end and at rest

Puddle is the main app that you use to chat to your friends.

You can link multiple Puddles together via a Levee, this allows you to have 
Puddle on your desktop, phone, space station, potato, whatever.

### Ponds & Pools

Ponds are hosted communal servers that are very similar to Discord servers.

Pools bring a lot of Ponds features forward, but are entirely peer-to-peer.

For Pools, Puddles all sync the state of the Pool with one another, so there's
no need for a central server being online at all times.

### Levee

Levee is a multitool for Puddle. It's completely 'blind', which means it has 
no method of decrypting your data, making it safe to host on rented servers.

- **Relays** for Puddle, acting as your main address.
- **Meshes** multiple Puddle instances together.
- **Seeds** Pools so that you don't have to keep your Puddles always online.
- **Stores** your Puddle history.
- **Voice**: Levee can act as a voice server to extend Pool chat rooms.

## Onboarding Your Friends

Puddle has been designed so that a self-hoster can easily run Levees for their 
friends to aid in adoption.

The easiest way to onboard your friends is to host the Levee for them, have them
install Puddle, then get them to connect their Puddle to the Levee you host for 
them.

Their Puddle will 'just work' because you're providing the infrastructure for 
them.

Levee is fully configurable, so as the administrator you can configure it to 
only provide the functions you allow. We recommend only allowing Relay and Voice
as those two use the least amount of bandwidth and never store anything to disk 
long term.


<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- GETTING STARTED -->
## Getting Started

Getting started is as simple as downloading the app from [our releases][releases-url] and running it: Windows, macOS
and Linux (an AppImage), or `puddled` alone for a server. The newest build of `dev`, untested beyond the automated tests,
is always at [dev-build](https://github.com/ezp2p/puddle/releases/tag/dev-build). See `docs/releases.md`.

You can preconfigure with the configuration file.

### Prerequisites

TBD

You'll need Qt headers to run though.

### Installation

There are no official installation steps just yet. We just ship compiled 
binaries for you to run.

To run the headless Puddle in Docker, take [compose.yaml](compose.yaml) and [.env.example](.env.example) (as `.env`),
and see [docs/docker.md](docs/docker.md):

```sh
docker compose up -d                      # with PUDDLE_ADVERTISE set in .env
docker exec -it puddle puddled --init     # once: shows your recovery phrase, then the Puddle starts
```

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- CONTRIBUTING -->
## Contributing

Contributions mean more to me than I could possible articulate.

If you're not a coder, you can still contribute by opening issues or letting us 
know on our Pond.

If you are a coder, we've written up a guide in CONTRIBUTING.md to help you get 
started. Don't worry, we're super chill here.

AI contributions are totally welcome. There's no need to hide that here :)

<!-- LICENSE -->
## License

Distributed under the Unlicense License. See `LICENSE.txt` for more information.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- CONTACT -->
## Contact

You can create GitHub issues for anything you need, or you can reach us on our 
Pond: 

```
pond://pond.ezp2p.org?invite=gjmp2glhotzyueldrtdxausldi&k=ii7ab5pvivns6xmmiboey6hu5fc7y3ih23ebghjysulnz6huruwq
```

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
[license-url]: https://github.com/ezp2p/puddle/blob/main/LICENSE.txt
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
