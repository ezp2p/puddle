<!-- Improved compatibility of back to top link: See: https://github.com/othneildrew/Best-README-Template/pull/73 -->
<a id="readme-top"></a>

<!-- PROJECT LOGO -->
<div align="center">
  <a href="https://github.com/ezp2p/puddle">
    <img src="images/logo.svg" alt="Logo" width="80" height="80">
  </a>

  <h3 align="center">Puddle</h3>

  <p align="center">
    A simple self hosted chat with <s>no</s> optional servers in the middle.
  </p>

  <!-- PROJECT SHIELDS -->

[![Contributors][contributors-shield]][contributors-url]
[![Forks][forks-shield]][forks-url]
[![Stargazers][stars-shield]][stars-url]
[![Issues][issues-shield]][issues-url]
[![MPL 2.0 License][license-shield]][license-url]

</div>



<!-- TABLE OF CONTENTS -->
<details>
  <summary>Table of Contents</summary>
  <ol>
    <li>
      <a href="#about-the-project">About The Project</a>
      <ul>
        <li><a href="#puddle-1">Puddle</a></li>
        <li><a href="#ponds--pools">Ponds &amp; Pools</a></li>
        <li><a href="#levee">Levee</a></li>
      </ul>
    </li>
    <li><a href="#getting-started">Getting Started</a></li>
    <li><a href="#onboarding-your-friends">Onboarding your Friends</a></li>
    <li><a href="#safety">Safety</a></li>
    <li><a href="#contributing">Contributing</a></li>
    <li><a href="#license">License</a></li>
    <li><a href="#contact">Contact</a></li>
  </ol>
</details>



<!-- ABOUT THE PROJECT -->
## About The Project

### Puddle

[![Puddle demo][product-screenshot]](images/demo.mov)

Puddle allows you to run your own chats directly on your computer without any 
servers in between.

- **No Accounts**: your profile lives entirely on your computer
- **No Central Server**: you connect to one another directly
- **Fully Encrypted**: all of your Puddle data is fully encrypted

Puddle is the main app that you use to chat to your friends.

You can link multiple Puddles together via a Levee, this allows you to have 
Puddle on your desktop, phone, space station, potato, whatever.

### Ponds & Pools

Ponds are hosted communal servers that are very similar to Discord servers.

Pools bring a lot of Pond features forward, but are entirely peer-to-peer.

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

You can configure what your Levee is capable of, so it can be as heavy or light
as you wish to allow it to be.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- Server Note -->
## Server Note

Quick note about servers because this project was originally intended to be 
purely P2P but has since evolved.

Servers were unavoidable for certain features like phone sync. Even if I do a 
Puddle "master" on the desktop and have the phone be a "client", that still 
makes the desktop a server.

I made decisions that push the project down a path more suited towards ease of 
use, but also ease of understanding.

Levee is the optional server you can run to unlock certain features, like 
syncing Puddles together. Puddle is the chat client. Pond is just the community 
server.

You can still use Puddle without servers. You'll just find that you have a more 
modern experience if you also use Levee.

At the least, it's still P2P in my eyes, because you have to run your own server.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- GETTING STARTED -->
## Getting Started

The fastest way to get started is to download Puddle from [our releases][releases-url]
and run the binary.

I'm working on getting repositories set up so that you can easily install with 
your distros package manager.

Running a Levee is as simple as: 

```yaml
services:
  levee:
    image: ghcr.io/ezp2p/levee:dev
    environment:
      LEVEE_ADDRESS: your.host.name
      LEVEE_PUBLIC_IP: your public IP
      LEVEE_TRUSTED_PROXIES: trusted proxies, if you're running a reverse proxy
    ports:
      - "3478:3478/udp" # For Voice Chats
      - "49160-49199:49160-49199/udp" # For Voice Chats
      - "443:8443" # For Puddle-to-Levee communications
    volumes:
      - levee:/data # Levee's key and everything it keeps

volumes:
  levee:
```

Once you have Puddle on your desktop and Levee sitting somewhere reliable, 
run docker compose logs levee on the server and copy the line starting levee://.
In Puddle, paste it into Settings → Levee and choose Join.

From there, the Levee is configured by Puddle. No need for CLI access.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

## Onboarding your Friends

Puddle and Levee are both built with onboarding your friends in mind.

My friends aren't going to set up Levees or install Puddles and figure it all
out. They're just going to sit on Discord and never move over. Your friends
might be similar.

To make adoption easier, it's as simple as:

1. Run the Levee for your friend, configure it as generously as you want.
2. Tell your friend to install Puddle however is easiest.
3. Give them the Levee join link and tell them where to set it.

Once that's done, the two of you will be able to chat via Puddle.

I would recommend only enabling voice and relay on Levee. That way you're not 
storing their messages long-term, and you're only burning bandwidth on them. If 
you host at home, your bandwidth's likely free.

## Safety

Puddle is designed to be as safe as possible to run on the open internet.

- API is only accessible to friends. You can lock down the friend request API endpoint by only permitting friend requests that carry a preshared passphrase.
- All communications are carried out by SSL using self-signed certificates (because we're not doing hostnames, remember?)
- All communications are encrypted with public/private key pairs anyway, so your encrypted message is sent via an encrypted web protocol.
- All data is encrypted on disk by Puddle; this gives us encryption at rest.
- When configured for storage or seeding, all Puddle and Pool data remains encrypted and Levee cannot decrypt it.
- When configured for relay, Levee is unable to decrypt what it is relaying to the Puddle.

**Puddle is not, however, a "high-assurance secure messaging application".**

The example that I give my LLM is mobile phones; users talk via a phone number 
(address), and the communication goes via their carrier. We keep the direct 
address part, let you be the carrier, and encrypt to protect against bad actors
on the internet.

We expect all Levee and Puddle operators to comply with lawful requests for 
information, however I will note that Levee is completely blind. Levee operators
cannot decrypt or view the data that they store for customers.

This is fine in Australian law however it might not be fine in your country.
It's worth looking into.

This is why I recommend that you only relay for friends, instead of storing 
their data for them.

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- CONTRIBUTING -->
## Contributing

Contributions mean more to me than I could possibly articulate.

If you're not a coder, you can still contribute by opening issues or letting us 
know on our Pond.

If you are a coder, we've written up a guide in [CONTRIBUTING.md](CONTRIBUTING.md) to help you get 
started. Don't worry, we're super chill here.

AI contributions are totally welcome. There's no need to hide that here :)

<p align="right">(<a href="#readme-top">back to top</a>)</p>

<!-- LICENSE -->
## License

Distributed under the Mozilla Public License 2.0. See [LICENSE.txt](LICENSE.txt). Third-party code keeps its own
licence.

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
[releases-url]: https://github.com/ezp2p/puddle/releases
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
